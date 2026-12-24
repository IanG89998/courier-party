// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/friend_progress.h"
#include "coop/player_sets.h"
#include "coop/searches.h"
#include "game/box_answers.h"
#include "game/game.h"
#include "game/gates.h"
#include "game/internal.h"
#include "game/script_vars.h"
#include "game/second_world.h"
#include "game/triggers.h"
#include "nvse/GameScript.h"

namespace game
{
    namespace
    {
        constexpr uintptr_t kRunScript = 0x005E2590;   // ScriptRunManager::Run
        constexpr uint32_t kEnteredMs = 2000;
        constexpr uint32_t kGiftMs = 10000;
        constexpr size_t kMostWaiting = 256;

        struct NamedSet
        {
            uint32_t quest = 0;
            uint16_t var = 0;
            bool forPlayer = false;   // the block itself says "player"
            bool trigger = false;
            bool adds = false;
        };
        std::map<uint32_t, std::vector<NamedSet>> g_sets;   // by script
        std::map<uint32_t, uint32_t> g_entered;             // trigger boxes our player stepped into, and when
        std::map<uint32_t, uint32_t> g_ranForUs;            // the host's: items' scripts that ran for our player, and when
        uint32_t g_gaveAt = 0;
        QuestAccept g_accept;
        bool g_off = false;   // by the lab
        std::vector<net::QuestProgress> g_waiting;

        const TESForm* FormAt(Script* script, uint16_t place)
        {
            uint32_t at = 0;
            for (auto it = script->refList.Begin(); !it.End(); ++it)
                if (++at == place)
                    return *it && !it->varIdx ? it->form : nullptr;
            return nullptr;
        }

        const std::vector<NamedSet>& SetsOf(Script* script)
        {
            static const std::vector<NamedSet> kNone;
            // while a save loads, a script can run before the game has turned its references' form IDs into pointers
            if (!(script->flags & TESForm::kFormFlags_Initialized))
                return kNone;
            auto [it, isNew] = g_sets.try_emplace(script->refID);
            if (!isNew)
                return it->second;
            for (const coop::PlayerSet& s : coop::SetsByPlayer(script->data, script->info.dataLength))
            {
                const TESForm* quest = FormAt(script, s.quest);
                const TESForm* who = s.who ? FormAt(script, s.who) : nullptr;
                bool player = who && (who == Player() || who->refID == 0x7);
                bool known = quest && (s.var ? quest->typeID == kFormType_TESQuest :
                    quest->typeID == kFormType_TESGlobal && !coop::IsClockGlobal(quest->refID));
                if (known && coop::IsSearchVar(quest->refID, s.var))
                    continue;   // each player's own: the host's game keeps it (UpdateSearches)
                if (known && (player || !s.who))
                    it->second.push_back({quest->refID, s.var, player, s.trigger, s.adds});
            }
            return it->second;
        }

        const net::ScriptVar* Find(const std::vector<net::ScriptVar>& in, uint32_t form, uint32_t var)
        {
            for (const net::ScriptVar& v : in)
                if (v.form == form && v.var == var)
                    return &v;
            return nullptr;
        }

        double Number(uint64_t bits)
        {
            double d;
            std::memcpy(&d, &bits, sizeof(d));
            return d;
        }

        uint64_t Bits(double d)
        {
            uint64_t bits;
            std::memcpy(&bits, &d, sizeof(bits));
            return bits;
        }

        std::vector<net::ScriptVar> ValuesOf(const std::vector<NamedSet>& sets)
        {
            std::vector<net::ScriptVar> out;
            std::set<uint32_t> read;
            for (const NamedSet& s : sets)
                if (read.insert(s.quest).second)
                    ReadScriptVars(LookupForm(s.quest), out);
            return out;
        }

        bool Gone(const TESObjectREFR* ref) { return !ref || !IsEnabled(ref) || (ref->flags & TESForm::kFormFlags_Deleted); }

        using RunScriptFn = bool(__thiscall*)(void*, Script*, TESObjectREFR*, void*, TESObjectREFR*, bool, bool, bool,
            float);
        RunScriptFn g_original = nullptr;

        bool __fastcall RunScriptHook(void* manager, void*, Script* script, TESObjectREFR* owner, void* locals,
            TESObjectREFR* container, bool partial, bool effectStart, bool effectFinish, float seconds)
        {
            auto run = [&] {
                AreaScriptRun area(script ? script->refID : 0);
                FriendsPlaceRun place(script && script->info.type == Script::eType_Object ? owner : nullptr);
                BoxRun box(script, owner, container, locals);
                return g_original(manager, script, owner, locals, container, partial, effectStart, effectFinish, seconds);
            };
            if (SecondWorldHoldsScript(owner) || GateHoldsScript(owner) ||
                (script && script->info.type == Script::eType_Quest && GateHoldsQuest(script->refID)))
                return true;
            if (!script || !script->data || script->info.type != Script::eType_Object || !script->refID ||
                net::IsMadeWhilePlaying(script->refID))
                return run();
            const std::vector<NamedSet>& sets = SetsOf(script);
            if (sets.empty())
                return run();

            if (!g_accept)
            {
                if (container != Player() && owner != Player())
                    return run();
                uint32_t id = script->refID;
                std::vector<net::ScriptVar> was = ValuesOf(sets);
                bool ok = run();
                if (!(ValuesOf(sets) == was))
                    g_ranForUs[id] = GetTickCount();
                return ok;
            }
            bool box = owner && owner != Player() && container != Player();
            std::vector<net::ScriptVar> before = ValuesOf(sets), mine;
            if (box)
                ReadScriptVars(owner, mine);
            uint32_t id = script->refID, ref = box && !net::IsMadeWhilePlaying(owner->refID) ? owner->refID : 0;
            bool wasGone = box && Gone(owner);
            bool ok = run();

            std::vector<net::ScriptVar> after = ValuesOf(sets);
            net::QuestProgress p;
            p.script = id;
            p.ref = ref;
            auto entered = g_entered.find(ref);
            bool stepped = entered != g_entered.end() && GetTickCount() - entered->second < kEnteredMs;
            for (const net::ScriptVar& v : after)
            {
                const net::ScriptVar* was = Find(before, v.form, v.var);
                if (!was || was->bits == v.bits)
                    continue;
                for (const NamedSet& s : sets)
                {
                    if (s.quest != v.form || s.var != v.var || !g_accept(v.form))
                        continue;
                    if (!s.forPlayer && (s.trigger ? !stepped : container != Player() && owner != Player()))
                        continue;   // for anyone, and it isn't our player
                    p.vars.push_back({v.form, v.var, s.adds ? Bits(Number(v.bits) - Number(was->bits)) : v.bits});
                    if (!v.var)
                        p.was.push_back(*was);
                    break;
                }
            }
            if (g_off || p.vars.empty() || g_waiting.size() >= kMostWaiting)
                return ok;
            if (ref)
            {
                std::vector<net::ScriptVar> mineAfter;
                ReadScriptVars(owner, mineAfter);
                for (const net::ScriptVar& v : mineAfter)
                {
                    const net::ScriptVar* was = Find(mine, v.form, v.var);
                    if (was && was->bits != v.bits)
                        p.own.push_back(v);
                }
                p.gone = !wasGone && Gone(owner);
            }
            if (p.vars.size() > net::kMaxProgressVars || p.own.size() > net::kMaxProgressVars)
                return ok;
            g_waiting.push_back(std::move(p));
            return ok;
        }
    }

    bool HookFriendProgress()
    {
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        if (!g_original)
            HookStart(kRunScript, kStart, sizeof(kStart),
                reinterpret_cast<const void*>(&RunScriptHook), g_original);
        return g_original != nullptr;
    }

    void NoteFriendProgress(QuestAccept accept)
    {
        g_accept = std::move(accept);
        g_waiting.clear();
        g_entered.clear();
    }

    void GaveEveryone()
    {
        g_gaveAt = GetTickCount();
    }

    std::vector<net::QuestProgress> TakeFriendProgress() { return std::exchange(g_waiting, {}); }

#ifdef NVCOOP_LAB
    void LabFriendProgress(bool on) { g_off = !on; }
#endif

    void EnteredTrigger(uint32_t ref)
    {
        if (g_accept)
            g_entered[ref] = GetTickCount();
    }

    ProgressResult ApplyFriendProgress(const net::QuestProgress& p, const QuestAccept& accept,
        std::vector<net::ScriptVar>& now)
    {
        TESForm* form = LookupForm(p.script);
        if (!form || form->typeID != kFormType_Script)
            return ProgressResult::Refused;
        const std::vector<NamedSet>& sets = SetsOf(static_cast<Script*>(form));
        for (const net::ScriptVar& v : p.vars)
        {
            bool sets_it = false;
            for (const NamedSet& s : sets)
                sets_it = sets_it || (s.quest == v.form && s.var == v.var);
            if (!sets_it || !accept(v.form))
                return ProgressResult::Refused;
        }

        std::vector<net::ScriptVar> here = ValuesOf(sets), own;
        TESObjectREFR* ref = p.ref ? LookupRef(p.ref) : nullptr;
        const void* extra = ref ? ExtraOf(ref, layout::kExtraScript) : nullptr;
        if (extra && At<const Script*>(extra, layout::kExtraScriptScript) != form)
            return ProgressResult::Refused;
        ReadScriptVars(ref, own);
        size_t same = 0;
        for (const net::ScriptVar& v : p.own)
        {
            const net::ScriptVar* mine = v.form == p.ref ? Find(own, v.form, v.var) : nullptr;
            same += mine && mine->bits == v.bits;
        }
        auto ran = g_ranForUs.find(p.script);
        uint32_t tick = GetTickCount();
        bool gift = !p.ref && g_gaveAt && tick - g_gaveAt < kGiftMs && ran != g_ranForUs.end() &&
            tick - ran->second < kGiftMs;
        bool already = gift || coop::AlreadyDone(p.own.size(), same, p.gone, ref && Gone(ref));
        for (const net::ScriptVar& v : p.vars)
        {
            const net::ScriptVar* mine = Find(here, v.form, v.var);
            if (!mine)
                continue;
            uint64_t bits = mine->bits;
            if (!already)
            {
                bool adds = false;
                for (const NamedSet& s : sets)
                    if (s.quest == v.form && s.var == v.var)
                    {
                        adds = s.adds;
                        break;
                    }
                // friends aren't sent the host's globals: a script that went by an old one has nothing to say here
                const net::ScriptVar* was = v.var || adds ? nullptr : Find(p.was, v.form, 0);
                bool old = !v.var && !adds && (!was || was->bits != mine->bits);
                if (!old)
                {
                    bits = adds ? Bits(Number(mine->bits) + Number(v.bits)) : v.bits;
                    WriteScriptVar(LookupForm(v.form), v.var, bits);
                }
            }
            now.push_back({v.form, v.var, bits});
        }
        if (already)
            return ProgressResult::Already;
        for (const net::ScriptVar& v : p.own)
            if (v.form == p.ref && ref && !WriteScriptVar(ref, v.var, v.bits))
                LOG_WARN("Quests: %08X's script hasn't run here yet; its variable %u isn't set", p.ref, v.var);
        if (p.gone && ref && !Gone(ref))
            SetEnabled(ref, false);
        return ProgressResult::Done;
    }
}
