// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/script_vars.h"

#include "coop/implants.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/party_items.h"
#include "log.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace game
{
    namespace
    {
        constexpr int kMostNodes = 4096;   // no list here is near this long: a guard against a broken one

        struct Node { void* data; const Node* next; };

        template <typename F> void Each(const void* list, F f)
        {
            int guard = 0;
            for (auto* n = static_cast<const Node*>(list); n && guard < kMostNodes; n = n->next, ++guard)
                if (n->data)
                    f(n->data);
        }

        const void* LocalsOf(const TESForm* form)
        {
            if (!form)
                return nullptr;
            if (form->typeID == kFormType_TESQuest)
                return At<const void*>(form, layout::kQuestLocals);
            const void* extra = ExtraOf(static_cast<const TESObjectREFR*>(form), layout::kExtraScript);
            return extra ? At<const void*>(extra, layout::kExtraScriptEventList) : nullptr;
        }

        // a script's list of references also names its variables that hold one
        bool HoldsRef(const Script* script, uint32_t var)
        {
            bool holds = false;
            if (script)
                Each(&script->refList, [&](void* r) {
                    holds = holds || static_cast<const Script::RefVariable*>(r)->varIdx == var;
                });
            return holds;
        }
    }

    void ReadScriptVars(const TESForm* form, std::vector<net::ScriptVar>& out)
    {
        if (form && form->typeID == kFormType_TESGlobal)
        {
            double value = static_cast<const TESGlobal*>(form)->data;
            uint64_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            out.push_back({form->refID, 0, bits});
            return;
        }
        const void* locals = LocalsOf(form);
        const void* vars = locals ? At<const void*>(locals, layout::kLocalsVars) : nullptr;
        const Script* script = locals ? At<const Script*>(locals, layout::kLocalsScript) : nullptr;
        Each(vars, [&](void* v) {
            net::ScriptVar var{form->refID, At<uint32_t>(v, layout::kVarId), At<uint64_t>(v, layout::kVarValue)};
            if (var.var && HoldsRef(script, var.var))
            {
                var.bits &= 0xFFFFFFFFu;
                if (net::IsMadeWhilePlaying(static_cast<uint32_t>(var.bits)))
                    return;
            }
            out.push_back(var);
        });
    }

    void ReadQuestScriptVars(bool (*accept)(uint32_t, const void*), const void* context,
        std::vector<net::ScriptVar>& out)
    {
        const void* data = *reinterpret_cast<const void* const*>(addr::kDataHandler);
        if (!data)
            return;
        Each(static_cast<const char*>(data) + layout::kDataHandlerQuests, [&](void* quest) {
            auto* form = static_cast<const TESForm*>(quest);
            if (LocalsOf(form) && accept(form->refID, context))
                ReadScriptVars(form, out);
        });
    }

    std::string ScriptVarName(const TESForm* form, uint32_t var)
    {
        const void* locals = LocalsOf(form);
        const Script* script = locals ? At<const Script*>(locals, layout::kLocalsScript) : nullptr;
        std::string name;
        if (script)
            Each(&script->varList, [&](void* v) {
                auto* info = static_cast<const VariableInfo*>(v);
                if (info->idx == var && info->name.m_data)
                    name = info->name.m_data;
            });
        return name;
    }

    bool WriteScriptVar(TESForm* form, uint32_t var, uint64_t bits)
    {
        if (form && form->typeID == kFormType_TESGlobal)
        {
            double value;
            std::memcpy(&value, &bits, sizeof(value));
            if (var)
                return false;
            static_cast<TESGlobal*>(form)->data = static_cast<float>(value);
            return true;
        }
        const void* locals = LocalsOf(form);
        bool written = false;
        Each(locals ? At<const void*>(locals, layout::kLocalsVars) : nullptr, [&](void* v) {
            if (written || At<uint32_t>(v, layout::kVarId) != var)
                return;
            *reinterpret_cast<uint64_t*>(static_cast<char*>(v) + layout::kVarValue) = bits;
            written = true;
        });
        return written;
    }

    bool SetOwnImplants()
    {
        TESForm* quest = LookupForm(coop::kClinicQuest);
        TESObjectREFR* player = Player();
        if (!quest || quest->typeID != kFormType_TESQuest || !player || !LocalsOf(quest) || !g_baseEndurance)
            return false;
        std::array<bool, coop::kImplants.size()> has{};
        for (size_t i = 0; i < has.size(); ++i)
        {
            int ranks = PerkRanks(coop::kImplants[i].perk);
            if (ranks < 0)
                return false;   // can't tell yet
            has[i] = ranks > 0;
        }
        double endurance = Number(g_baseEndurance, player);
        if (!(endurance >= 1))
            return false;
        coop::ImplantState state = coop::CountImplants(has, static_cast<int>(endurance));
        std::vector<net::ScriptVar> now;
        ReadScriptVars(quest, now);
        int changed = 0;
        auto set = [&](uint32_t var, double value) {
            uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            for (const net::ScriptVar& v : now)
                if (v.var == var && v.bits != bits && WriteScriptVar(quest, var, bits))
                    ++changed;
        };
        for (size_t i = 0; i < has.size(); ++i)
            set(coop::kImplants[i].var, has[i] ? 1 : 0);
        set(coop::kImplantCountVar, state.count);
        set(coop::kImplantLimitVar, state.full ? 1 : 0);
        if (changed)
            LOG_INFO("Implants: ours are %d of %d; %d of the clinic's variables set to that", state.count,
                static_cast<int>(endurance), changed);
        return changed != 0;
    }

    std::vector<TESObjectREFR*> RefsOfLine(void* info, bool onEnd, TESObjectREFR* speaker)
    {
        std::vector<TESObjectREFR*> out;
        auto add = [&](TESObjectREFR* ref) {
            if (ref && ref != Player() && std::find(out.begin(), out.end(), ref) == out.end())
                out.push_back(ref);
        };
        add(speaker);
        if (const Script* script = ResultScript(info, onEnd))
            Each(&script->refList, [&](void* r) {
                const TESForm* form = static_cast<const Script::RefVariable*>(r)->form;
                add(form ? LookupRef(form->refID) : nullptr);
            });
        return out;
    }

    std::vector<net::HeldItem> HeldForLine(void* info, bool onEnd)
    {
        std::vector<net::HeldItem> out;
        const Script* script = ResultScript(info, onEnd);
        TESObjectREFR* player = Player();
        if (!script || !player)
            return out;
        Each(&script->refList, [&](void* r) {
            TESForm* form = static_cast<const Script::RefVariable*>(r)->form;
            if (!form || net::IsMadeWhilePlaying(form->refID) || out.size() >= net::kMaxLineHeld)
                return;
            bool note = form->typeID == kFormType_BGSNote;
            if (form->typeID == kFormType_BGSPerk)
                return out.push_back({form->refID, PerkRanks(form->refID) > 0 ? 1 : 0});
            if (note || IsItem(form->refID))
                out.push_back({form->refID, std::clamp(note ? HasNote(form) ? 1 : 0 : ItemCount(player, form), 0,
                    net::kMaxHeldCount)});
        });
        return out;
    }
}
