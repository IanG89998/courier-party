// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/party_items.h"

#include "coop/clock.h"
#include "coop/coop.h"
#include "coop/party_items.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include <algorithm>
#include <array>
#include <string>
#include <map>
#include <set>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 1000;
        uint32_t g_nextLook = 0;
        uint32_t g_changesSeen = 0;

        struct Holds
        {
            std::map<uint32_t, int32_t> items;
            std::set<uint32_t> notes;
        };
        std::map<uint8_t, Holds> g_others;   // the other players', by player
        std::set<uint32_t> g_said;

        bool g_speaking = false;   // a friend's line is running here
        uint8_t g_speaker = 0;
        std::map<uint32_t, int32_t> g_speakerHeld;
        net::TalkerStats g_speakerStats;
        std::map<uint32_t, int32_t> g_oursPromised;   // taken from our player by that line, not done yet
        std::vector<PartyTake> g_takes;

        Cmd_Eval g_itemCountEval = nullptr, g_hasNoteEval = nullptr;
        Cmd_Execute g_itemCountRun = nullptr, g_hasNoteRun = nullptr;
        Cmd_Execute g_hasPerkRun = nullptr, g_tagSkillRun = nullptr, g_baseValueRun = nullptr;
        constexpr const char* kSkillNames[net::TalkerStats::kSkills] = {"Barter", nullptr, "EnergyWeapons", "Explosives",
            "Lockpick", "Medicine", "MeleeWeapons", "Repair", "Science", "Guns", "Sneak", "Speech", "Survival",
            "Unarmed"};   // 33 is the unused Big Guns
        constexpr const char* kSpecialNames[7] = {"Strength", "Perception", "Endurance", "Charisma", "Intelligence",
            "Agility", "Luck"};

        bool IsNote(const TESForm* form) { return form && form->typeID == kFormType_BGSNote; }
        bool IsPartys(const TESForm* form) { return form && (IsNote(form) || (form->flags & layout::kQuestItem)); }

        // stops when <f> says false
        template <typename F> void EachNote(F f)
        {
            struct Node { const TESForm* note; const Node* next; };
            const TESObjectREFR* player = Player();
            auto* n = player ? reinterpret_cast<const Node*>(reinterpret_cast<const char*>(player) +
                layout::kPlayerNotes) : nullptr;
            for (int guard = 0; n && guard < 8192; n = n->next, ++guard)
                if (n->note && !f(n->note))
                    return;
        }

        int32_t HeldBy(const Holds& h, const TESForm* form)
        {
            if (IsNote(form))
                return static_cast<int32_t>(h.notes.count(form->refID));
            auto it = h.items.find(form->refID);
            return it == h.items.end() ? 0 : it->second;
        }

        int32_t Ours(TESForm* form)
        {
            int32_t have = IsNote(form) ? HasNote(form) ? 1 : 0 : ItemCount(Player(), form);
            auto it = g_oursPromised.find(form->refID);
            return it == g_oursPromised.end() ? have : (std::max)(0, have - it->second);
        }

        // everyone who has it but the player talking
        std::vector<coop::Holder> OtherHolders(TESForm* form)
        {
            std::vector<coop::Holder> out;
            if (g_speaking)
                if (int32_t n = Ours(form); n > 0)
                    out.push_back({coop::kHostPlayerId, n});
            for (const auto& [player, holds] : g_others)
                if (int32_t n = HeldBy(holds, form); n > 0 && !(g_speaking && player == g_speaker))
                    out.push_back({player, n});
            return out;
        }

        // false: not known (an item the line doesn't name itself, and not a quest item)
        bool SpeakerHolds(const TESForm* form, int32_t& count)
        {
            auto it = g_speakerHeld.find(form->refID);
            if (it != g_speakerHeld.end())
            {
                count = it->second;
                return true;
            }
            auto who = g_others.find(g_speaker);
            count = who == g_others.end() ? 0 : HeldBy(who->second, form);
            return IsPartys(form);
        }

        void Lifted(const TESForm* form, double own, double now)
        {
            if (now > own && g_said.size() < 256 && g_said.insert(form->refID).second)
                LOG_INFO("Party items: %08X counts in conversations: another player has it (%.0f here, %.0f counted)",
                    form->refID, own, now);
        }

        // a condition about our player (all of a dialogue line's conditions are checked in the talking player's game)
        void CountParty(TESForm* form, double* result)
        {
            if (!result || !IsPartys(form) || g_others.empty() || GetCurrentThreadId() != g_mainThread)
                return;
            double own = *result;
            *result = (std::max)(own, static_cast<double>(coop::MostHeld(0, OtherHolders(form))));
            Lifted(form, own, *result);
        }

        bool ItemCountCondition(COMMAND_ARGS_EVAL)
        {
            bool done = g_itemCountEval(thisObj, arg1, arg2, result);
            if (done && thisObj && thisObj == Player())
                CountParty(static_cast<TESForm*>(arg1), result);
            return done;
        }

        bool HasNoteCondition(COMMAND_ARGS_EVAL)
        {
            bool done = g_hasNoteEval(thisObj, arg1, arg2, result);
            if (done)
                CountParty(static_cast<TESForm*>(arg1), result);
            return done;
        }

        // the same question in a line's script
        bool AskedInLine(Cmd_Execute original, bool onAnyone, COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            bool done = original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (!done || !InLineScript() || !scriptObj || g_ourScripts.count(scriptObj) ||
                !(onAnyone || (thisObj && (thisObj == Player() || (g_speaking && thisObj == LineStandIn())))))
                return done;
            TESForm* form = nullptr;
            if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form) || !form)
                return done;
            double own = *result;
            int32_t held = 0;
            if (g_speaking && SpeakerHolds(form, held))
                *result = held;
            if (IsPartys(form))
                *result = (std::max)(*result, static_cast<double>(coop::MostHeld(0, OtherHolders(form))));
            Lifted(form, own, *result);
            return done;
        }

        bool ItemCountInScript(COMMAND_ARGS) { return AskedInLine(g_itemCountRun, false, PASS_COMMAND_ARGS); }
        bool HasNoteInScript(COMMAND_ARGS) { return AskedInLine(g_hasNoteRun, true, PASS_COMMAND_ARGS); }

        // other questions a friend's line asks about the player talking: answered with what their game said
        bool AsksSpeaker(TESObjectREFR* thisObj, Script* scriptObj)
        {
            return g_speaking && scriptObj && !g_ourScripts.count(scriptObj) && GetCurrentThreadId() == g_mainThread &&
                (!thisObj || thisObj == Player() || thisObj == LineStandIn());
        }
        bool HasPerkInScript(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            bool done = g_hasPerkRun(PASS_COMMAND_ARGS);
            TESForm* perk = nullptr;
            if (AsksSpeaker(thisObj, scriptObj) && thisObj &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &perk) && perk)
                if (auto it = g_speakerHeld.find(perk->refID); it != g_speakerHeld.end())
                    *result = it->second > 0 ? 1 : 0;
            return done;
        }
        bool TagSkillInScript(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr, skill = 0;
            bool done = g_tagSkillRun(PASS_COMMAND_ARGS);
            if (AsksSpeaker(nullptr, scriptObj) &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &skill) &&
                skill - net::TalkerStats::kFirstSkill < net::TalkerStats::kSkills)
                *result = (g_speakerStats.tagged >> (skill - net::TalkerStats::kFirstSkill)) & 1;
            return done;
        }
        bool BaseValueInScript(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr, value = 0;
            bool done = g_baseValueRun(PASS_COMMAND_ARGS);
            if (AsksSpeaker(thisObj, scriptObj) && thisObj &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &value) &&
                value - net::TalkerStats::kFirstSpecial < 7)
                if (uint8_t v = g_speakerStats.special[value - net::TalkerStats::kFirstSpecial])
                    *result = v;
            return done;
        }

        net::PartyItems Mine()
        {
            net::PartyItems mine;
            std::vector<Item> all;
            std::map<uint32_t, int32_t> items;
            if (Contents(Player(), all))
                for (const Item& i : all)
                    if (const TESForm* form = LookupForm(i.id); form && (form->flags & layout::kQuestItem) &&
                        !net::IsMadeWhilePlaying(i.id))
                        items[i.id] += i.count;
            for (const auto& [form, count] : items)
                if (mine.items.size() < net::kMaxPartyItems)
                    mine.items.push_back({form, (std::min)(count, net::kMaxHeldCount)});
            EachNote([&](const TESForm* note) {
                if (mine.notes.size() < net::kMaxPartyNotes && !net::IsMadeWhilePlaying(note->refID))
                    mine.notes.push_back(note->refID);
                return true;
            });
            std::sort(mine.notes.begin(), mine.notes.end());
            return mine;
        }
    }

    bool HasNote(const TESForm* note)
    {
        bool has = false;
        EachNote([&](const TESForm* n) { return !(has = n == note); });
        return has;
    }

    bool WatchPartyItems()
    {
        if (g_itemCountEval)
            return true;
        auto* count = g_cmdTable ? const_cast<CommandInfo*>(g_cmdTable->GetByName("GetItemCount")) : nullptr;
        auto* note = g_cmdTable ? const_cast<CommandInfo*>(g_cmdTable->GetByName("GetHasNote")) : nullptr;
        if (!count || !count->eval || !count->execute || !note || !note->eval || !note->execute)
            return false;
        g_itemCountEval = count->eval;
        g_itemCountRun = count->execute;
        g_hasNoteEval = note->eval;
        g_hasNoteRun = note->execute;
        count->eval = &ItemCountCondition;
        count->execute = &ItemCountInScript;
        note->eval = &HasNoteCondition;
        note->execute = &HasNoteInScript;
        LOG_INFO("Party items: conversations count every player's quest items and notes");
        struct { const char* name; Cmd_Execute* original; Cmd_Execute ours; } asked[] = {
            {"HasPerk", &g_hasPerkRun, &HasPerkInScript}, {"IsPlayerTagSkill", &g_tagSkillRun, &TagSkillInScript},
            {"GetBaseActorValue", &g_baseValueRun, &BaseValueInScript}};
        for (auto& a : asked)
            if (auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName(a.name)); c && c->execute)
            {
                *a.original = c->execute;
                c->execute = a.ours;
            }
            else
                LOG_WARN("Party items: no %s command; a friend's line asks it about the wrong player", a.name);
        return true;
    }

    void UpdatePartyItems(coop::Coop& coop, uint32_t now)
    {
        if (!coop.InGame())
        {
            g_others.clear();
            g_said.clear();
            return;
        }
        if (g_changesSeen != coop.PartyItemsChanges() || g_others.size() != coop.PartyItems().size())
        {
            g_changesSeen = coop.PartyItemsChanges();
            g_others.clear();
            for (const auto& [player, m] : coop.PartyItems())
            {
                Holds& h = g_others[player];
                for (const net::HeldItem& i : m.items)
                    h.items[i.form] = i.count;
                h.notes.insert(m.notes.begin(), m.notes.end());
            }
        }
        if (coop.Remotes().empty() || !coop::IsDue(now, g_nextLook))
            return;
        g_nextLook = now + kLookMs;
        coop.SetMyItems(Mine());
    }

    net::TalkerStats OurTalkerStats()
    {
        static Script* s_stats = [] {
            std::string text = "float fV\nBegin Function {}\n  set fV to 0\n";
            double unit = 1;
            for (const char* skill : kSkillNames)
            {
                if (skill)
                    text += "  if IsPlayerTagSkill " + std::string(skill) + "\n    set fV to fV + " +
                        std::to_string(static_cast<uint32_t>(unit)) + "\n  endif\n";
                unit *= 2;
            }
            return Compile("tagged skills", text + "  SetFunctionValue fV\nEnd\n");
        }();
        static const std::array<Script*, 7> s_special = [] {
            std::array<Script*, 7> out{};
            for (int i = 0; i < 7; ++i)
                out[i] = Compile("base special", "float fV\nBegin Function {}\n  set fV to GetBaseActorValue " +
                    std::string(kSpecialNames[i]) + "\n  SetFunctionValue fV\nEnd\n");
            return out;
        }();
        net::TalkerStats out;
        if (s_stats)
            out.tagged = static_cast<uint16_t>(static_cast<uint32_t>(Number(s_stats, Player())) &
                ((1u << net::TalkerStats::kSkills) - 1));
        for (int i = 0; i < 7; ++i)
            if (s_special[i])
                out.special[i] = static_cast<uint8_t>(std::clamp(Number(s_special[i], Player()), 0.0f, 255.0f));
        return out;
    }

    void LineSpeakerHolds(uint8_t player, const std::vector<net::HeldItem>& held, const net::TalkerStats& stats)
    {
        g_speakerStats = stats;
        g_speaking = true;
        g_speaker = player;
        g_speakerHeld.clear();
        g_oursPromised.clear();
        for (const net::HeldItem& h : held)
            g_speakerHeld[h.form] = h.count;
    }

    void LineSpeakerDone()
    {
        g_speaking = false;
        g_speakerHeld.clear();
        g_oursPromised.clear();
    }

    int32_t SpeakersShare(TESForm* form, int32_t count)
    {
        if (!IsPartys(form) || count < 1)
            return count;
        bool note = IsNote(form);
        std::vector<coop::Holder> others = OtherHolders(form);
        int32_t own = 0;
        if (!g_speaking)
            own = Ours(form);
        else
            SpeakerHolds(form, own);
        // a note is known or not: one that is taken goes from everyone who has it
        std::vector<coop::Holder> takes = note ? others : coop::TakeFromOthers(count, own, others);
        int32_t given = 0;
        for (const coop::Holder& t : takes)
        {
            PartyTake take{t.player, {}};
            take.command.kind = note ? net::PlayerCommandKind::RemoveNote : net::PlayerCommandKind::RemoveItem;
            take.command.form = form->refID;
            take.command.n[0] = note ? 0 : t.count;
            g_takes.push_back(take);
            given += t.count;
            if (g_speaking && t.player == coop::kHostPlayerId)
                g_oursPromised[form->refID] += t.count;
            else if (note)
                g_others[t.player].notes.erase(form->refID);
            else
                g_others[t.player].items[form->refID] -= t.count;
            LOG_INFO("Party items: a conversation takes %08X x%d from player %u, who has it", form->refID, t.count,
                t.player);
        }
        int32_t share = note ? count : (std::max)((std::min)(own, count), count - given);
        if (g_speaking)
        {
            int32_t left = (std::max)(0, own - share);
            g_speakerHeld[form->refID] = left;
            if (auto who = g_others.find(g_speaker); who != g_others.end())
            {
                if (note)
                    who->second.notes.erase(form->refID);
                else if (who->second.items.count(form->refID))
                    who->second.items[form->refID] = left;
            }
        }
        return share;
    }

    std::vector<PartyTake> TakePartyTakes()
    {
        std::vector<PartyTake> out = std::move(g_takes);
        g_takes.clear();
        return out;
    }
}
