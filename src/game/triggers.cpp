// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/triggers.h"
#include "game/far_cells.h"
#include "coop/coop.h"
#include "coop/quests.h"
#include "coop/trigger_quests.h"
#include "game/friend_progress.h"
#include "game/gates.h"
#include "game/internal.h"
#include "game/standins.h"
#include "nvse/GameScript.h"
#include "nvse/CommandTable.h"
#include <algorithm>
#include <cmath>

namespace game
{
    namespace
    {
        constexpr uint32_t kMarkEnter = 0x20000000;
        constexpr uint32_t kMarkLeave = 0x40000000;
        constexpr uint32_t kMarkInside = 0x10000000;   // OnTrigger
        constexpr uint32_t kAreaWaitMs = 60000;        // the host's game may still be loading the friend's place
        constexpr uint32_t kAreaLateMs = 90000;        // what an area does later is still for the friend who set it off
        constexpr size_t kMostAreas = 64;
        constexpr float kInAreaReach = 5000;           // more than the largest area
        constexpr uint8_t kRunningOrCompleted = 0x03;   // of a quest's flags

        struct TestedQuest
        {
            uint32_t quest = 0;
            uint8_t flags = 0;   // as the trigger's script last saw them
        };
        std::map<uint32_t, std::vector<TestedQuest>> g_inside;   // the boxes our player is in, that ask for a quest
        const StandIns* g_players = nullptr;
        Cmd_Execute g_teammateOriginal = nullptr;
        bool g_stepping = false;

        struct AreaWaiting
        {
            uint8_t player = 0;
            net::AreaStep step;
            uint32_t until = 0;
        };
        struct AreaRan
        {
            uint8_t player = 0;
            uint32_t until = 0;
            std::set<uint32_t> boxes;
            bool said = false;
        };
        std::vector<net::AreaStep> g_areaSteps;            // a friend's own, to tell the host
        std::vector<AreaWaiting> g_areasWaiting;           // the host's
        std::map<uint32_t, AreaRan> g_areasRan;            // by script
        std::set<uint32_t> g_hostIn;                       // of those areas, the ones the host's player is in
        std::vector<std::string> g_areaLoadOrder;
        bool g_areaFriend = false, g_areaHost = false;
        int g_areaPlayer = 0;                              // the friend the script running now runs for; 0: none
        Cmd_Execute g_startCombatOriginal = nullptr, g_addReputationOriginal = nullptr;
        Cmd_Execute g_placeAtMeOriginal = nullptr;

        // An area the host runs for us makes its people in the host's game, and we get copies of those: made here too,
        // each would stand there twice, ours frozen
        bool PlaceAtMeWatched(COMMAND_ARGS)
        {
            if (g_areaFriend && scriptObj && scriptData && coop::RunsForFriend(scriptObj->refID, g_areaLoadOrder))
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESForm* what = nullptr;
                int32_t count = 1, distance = 0, direction = 0;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &what, &count, &distance,
                    &direction) && what && (what->typeID == kFormType_TESNPC || what->typeID == kFormType_TESCreature ||
                    what->typeID == kFormType_TESLevCharacter || what->typeID == kFormType_TESLevCreature))
                {
                    LOG_INFO("Areas: script %08X makes %08X in the host's game; not made here too", scriptObj->refID,
                        what->refID);
                    *result = 0;
                    return true;
                }
            }
            return g_placeAtMeOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        std::vector<coop::Pose> g_othersAt;
        Cmd_Execute g_getDistanceOriginal = nullptr;

        bool GetDistanceWatched(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            bool done = g_getDistanceOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (g_othersAt.empty() || !scriptObj || !scriptData || !thisObj || !result ||
                !coop::WaitsTillAllAreAway(scriptObj->refID, g_areaLoadOrder))
                return done;
            TESObjectREFR* target = nullptr;
            if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &target) || !target ||
                (thisObj == Player()) == (target == Player()))
                return done;
            coop::Pose at;
            if (!GetPose(thisObj == Player() ? target : thisObj, at))
                return done;
            for (const coop::Pose& other : g_othersAt)
                if (other.space == at.space)
                {
                    const double x = other.x - at.x, y = other.y - at.y, z = other.z - at.z;
                    *result = (std::min)(*result, std::sqrt(x * x + y * y + z * z));
                }
            return done;
        }

        // "Attack the player": the friend who is there, not the host's player somewhere else
        bool StartCombatWatched(COMMAND_ARGS)
        {
            if (g_areaPlayer && thisObj && scriptObj && !g_ourScripts.count(scriptObj))
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* target = nullptr;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &target) && target &&
                    target == Player())
                {
                    static Script* s_attack = Compile("area's attack",
                        "ref rWho\nBegin Function {rWho}\n  StartCombat rWho\nEnd\n");
                    TESObjectREFR* them = g_players ? g_players->Character(static_cast<uint8_t>(g_areaPlayer)) : nullptr;
                    if (them && s_attack)
                        g_scripts->CallFunctionAlt(s_attack, thisObj, 1, them);
                    LOG_INFO("Areas: script %08X has %08X attack the player: %s", scriptObj->refID, thisObj->refID,
                        them && s_attack ? "the friend who is there" : "nobody, the friend isn't there any more");
                    *result = 0;
                    return true;
                }
            }
            return g_startCombatOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        // the friend's own game gives it, and shares it
        bool AddReputationWatched(COMMAND_ARGS)
        {
            if (g_areaPlayer)
            {
                LOG_INFO("Areas: AddReputation from script %08X not done here (the friend's game gives it)",
                    scriptObj ? scriptObj->refID : 0);
                *result = 0;
                return true;
            }
            return g_addReputationOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        bool TeammateWatched(COMMAND_ARGS)
        {
            bool done = g_teammateOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (thisObj && result && !*result && scriptObj && !g_ourScripts.count(scriptObj) && g_players &&
                g_players->IsStandIn(thisObj))
            {
                static std::set<uint32_t> s_said;
                if (s_said.insert(scriptObj->refID).second)
                    LOG_INFO("Triggers: script %08X asks whether another player's character is a companion: yes",
                        scriptObj->refID);
                *result = 1;
            }
            return done;
        }

        uint8_t* QuestFlags(uint32_t quest)
        {
            TESForm* form = LookupForm(quest);
            return form && form->typeID == kFormType_TESQuest ? reinterpret_cast<uint8_t*>(form) + layout::kQuestFlags : nullptr;
        }

        Script* ScriptOf(const TESObjectREFR* ref)
        {
            const void* extra = ExtraOf(ref, layout::kExtraScript);
            return extra ? At<Script*>(extra, layout::kExtraScriptScript) : nullptr;
        }

        std::vector<TestedQuest> TestedBy(Script* script)
        {
            std::vector<TestedQuest> out;
            // not initialized: its references are still form IDs, not pointers
            if (!script || !script->data || !(script->flags & TESForm::kFormFlags_Initialized))
                return out;
            for (uint16_t index : coop::TriggerQuestTests(script->data, script->info.dataLength))
            {
                uint32_t at = 0;
                for (auto it = script->refList.Begin(); !it.End(); ++it)
                    if (++at == index && *it && it->form && !it->varIdx)
                        if (const uint8_t* flags = QuestFlags(it->form->refID))
                            out.push_back({it->form->refID, static_cast<uint8_t>(*flags & kRunningOrCompleted)});
            }
            return out;
        }

        void NoteArea(TESObjectREFR* box, bool in)
        {
            if (!g_areaFriend && !g_areaHost)
                return;
            const Script* script = ScriptOf(box);
            if (!script || net::IsMadeWhilePlaying(box->refID) || !coop::RunsForFriend(script->refID, g_areaLoadOrder))
                return;
            if (g_areaFriend)
            {
                if (g_areaSteps.size() < kMostAreas)
                    g_areaSteps.push_back({box->refID, script->refID, in});
                return;
            }
            if (in)
            {
                g_hostIn.insert(box->refID);
                g_areasRan.erase(script->refID);   // from here on it acts on the host's player, who is there
            }
            else
                g_hostIn.erase(box->refID);
        }

        void OnEnter(TESObjectREFR*, void* parameters)
        {
            auto** args = static_cast<void**>(parameters);
            auto* box = args ? static_cast<TESObjectREFR*>(args[0]) : nullptr;
            if (g_stepping || !box || !args[1] || args[1] != Player())
                return;
            EnteredTrigger(box->refID);
            StoodInGate(box->refID, true);
            NoteArea(box, true);
            std::vector<TestedQuest> quests = TestedBy(ScriptOf(box));
            if (!quests.empty())
            {
                LOG_DEBUG("Triggers: our player is in %08X, whose script asks for %zu quests", box->refID, quests.size());
                g_inside[box->refID] = std::move(quests);
            }
        }

        void OnLeave(TESObjectREFR*, void* parameters)
        {
            auto** args = static_cast<void**>(parameters);
            auto* box = args ? static_cast<TESObjectREFR*>(args[0]) : nullptr;
            if (g_stepping || !box || !args[1] || args[1] != Player())
                return;
            StoodInGate(box->refID, false);
            NoteArea(box, false);
            g_inside.erase(box->refID);
        }

        void Step(TESObjectREFR* box, uint32_t mark)
        {
            reinterpret_cast<bool(__cdecl*)(TESForm*, void*, uint32_t)>(addr::kMarkScriptEvent)(Player(),
                &box->extraDataList, mark);
            reinterpret_cast<void(__thiscall*)(TESObjectREFR*, TESObjectREFR*)>(addr::kSetActionRef)(box, Player());
            reinterpret_cast<bool(__thiscall*)(TESObjectREFR*)>(addr::kRunRefScript)(box);
        }

        void SetFlags(const std::vector<TestedQuest>& quests, bool asSeen, const std::vector<uint8_t>& now)
        {
            for (size_t i = 0; i < quests.size(); ++i)
                if (uint8_t* flags = QuestFlags(quests[i].quest))
                    *flags = asSeen ? static_cast<uint8_t>((now[i] & ~kRunningOrCompleted) | quests[i].flags) : now[i];
        }
    }

    bool WatchTriggers(const StandIns& standIns)
    {
        static bool s_done = false;
        g_players = &standIns;
        if (s_done)
            return true;
        if (!g_cmdTable || !g_events)
            return false;
        auto* teammate = const_cast<CommandInfo*>(g_cmdTable->GetByName("GetPlayerTeammate"));
        auto* attack = const_cast<CommandInfo*>(g_cmdTable->GetByName("StartCombat"));
        auto* reputation = const_cast<CommandInfo*>(g_cmdTable->GetByName("AddReputation"));
        auto* place = const_cast<CommandInfo*>(g_cmdTable->GetByName("PlaceAtMe"));
        if (!attack || !attack->execute || !reputation || !reputation->execute || !place || !place->execute)
            return false;
        if (!teammate || !teammate->execute || !g_events->SetNativeEventHandler("OnTriggerEnter", OnEnter) ||
            !g_events->SetNativeEventHandler("OnTriggerLeave", OnLeave))
            return false;
        g_teammateOriginal = teammate->execute;
        teammate->execute = &TeammateWatched;
        g_startCombatOriginal = attack->execute;
        attack->execute = &StartCombatWatched;
        g_addReputationOriginal = reputation->execute;
        reputation->execute = &AddReputationWatched;
        g_placeAtMeOriginal = place->execute;
        place->execute = &PlaceAtMeWatched;
        if (auto* distance = const_cast<CommandInfo*>(g_cmdTable->GetByName("GetDistance")); distance && distance->execute)
        {
            g_getDistanceOriginal = distance->execute;
            distance->execute = &GetDistanceWatched;
        }
        else
            LOG_WARN("Areas: no GetDistance command; Janet and Vulpes may leave in front of a friend");
        s_done = true;
        return true;
    }

    void UpdateTriggers(bool inGame)
    {
        if (!inGame || g_inside.empty() || !Player())
            return;
        for (auto it = g_inside.begin(); it != g_inside.end();)
        {
            TESObjectREFR* box = LookupRef(it->first);
            if (!box || !box->GetNiNode())   // gone, or its area isn't loaded: we're no longer in it
            {
                it = g_inside.erase(it);
                continue;
            }
            std::vector<uint8_t> now;
            bool changed = false;
            for (const TestedQuest& q : it->second)
            {
                const uint8_t* flags = QuestFlags(q.quest);
                now.push_back(flags ? *flags : q.flags);
                changed = changed || (now.back() & kRunningOrCompleted) != q.flags;
            }
            if (changed)
            {
                LOG_INFO("Triggers: a quest that %08X's script asks for started or ended while our player is in it; "
                    "stepping out and in again", box->refID);
                g_stepping = true;
                SetFlags(it->second, true, now);
                Step(box, kMarkLeave);
                SetFlags(it->second, false, now);
                Step(box, kMarkEnter);
                g_stepping = false;
                for (size_t i = 0; i < now.size(); ++i)
                    it->second[i].flags = now[i] & kRunningOrCompleted;
            }
            ++it;
        }
    }

    void StepInAgain(TESObjectREFR* box)
    {
        if (!box || !Player())
            return;
        g_stepping = true;
        Step(box, kMarkEnter);
        g_stepping = false;
    }

    void ForgetTriggers()
    {
        g_inside.clear();
        g_areaSteps.clear();
        g_areasWaiting.clear();
        g_areasRan.clear();
        g_hostIn.clear();
        g_areaFriend = g_areaHost = false;
    }

    AreaScriptRun::AreaScriptRun(uint32_t script) : m_before(g_areaPlayer)
    {
        if (g_areasRan.empty())
            return;
        auto it = g_areasRan.find(script);
        if (it == g_areasRan.end() || coop::IsDue(GetTickCount(), it->second.until))
            return;
        g_areaPlayer = it->second.player;
        m_holds = true;
        HoldPlayerEffects(true);
    }

    AreaScriptRun::~AreaScriptRun()
    {
        if (!m_holds)
            return;
        HoldPlayerEffects(false);
        g_areaPlayer = m_before;
    }

    void SetOthersAt(const std::vector<coop::Pose>& others)
    {
        g_othersAt = others;
    }

    void UpdateAreas(coop::Coop& coop, uint32_t now)
    {
        bool host = coop.GetRole() == coop::Role::Host, joined = coop.GetRole() == coop::Role::Friend;
        if (!coop.InGame() || !Player() || (!host && !joined))
        {
            g_areaFriend = g_areaHost = false;
            g_areaSteps.clear();
            return;
        }
        if (g_areaFriend != joined || g_areaHost != host)
        {
            g_areaLoadOrder = LoadOrder();
            g_areaFriend = joined;
            g_areaHost = host;
        }
        if (joined)
        {
            for (const net::AreaStep& s : std::exchange(g_areaSteps, {}))
            {
                coop.SendAreaStep(s);
                LOG_INFO("Areas: we stepped %s %08X (script %08X); told the host", s.in ? "into" : "out of", s.ref,
                    s.script);
            }
            return;
        }
        for (const auto& [player, step] : coop.TakeAreaSteps())
            if (!coop::RunsForFriend(step.script, g_areaLoadOrder))
                LOG_WARN("Areas: %s stepped into %08X, whose script %08X isn't one we run for them; REFUSED",
                    coop.NameOf(player).c_str(), step.ref, step.script);
            else if (g_areasWaiting.size() < kMostAreas)
                g_areasWaiting.push_back({player, step, now + kAreaWaitMs});
        std::set<uint32_t> stillWaiting;   // a box's steps run in the order they came
        for (auto it = g_areasWaiting.begin(); it != g_areasWaiting.end();)
        {
            const AreaWaiting w = *it;
            std::string who = coop.NameOf(w.player);
            TESObjectREFR* box = stillWaiting.count(w.step.ref) ? nullptr : LookupRef(w.step.ref);
            coop::Pose them, at;
            bool here = box && ScriptOf(box) && coop.PlayerPose(w.player, them) && GetPose(box, at) &&
                coop::Within(them, at, LoadedReach());
            if (!here && !coop::IsDue(now, w.until))
            {
                stillWaiting.insert(w.step.ref);
                ++it;
                continue;
            }
            it = g_areasWaiting.erase(it);
            if (!here)
            {
                LOG_WARN("Areas: %s stepped %s %08X, but that place isn't loaded here; not run", who.c_str(),
                    w.step.in ? "into" : "out of", w.step.ref);
                continue;
            }
            if (ScriptOf(box)->refID != w.step.script)
            {
                LOG_WARN("Areas: %08X has another script here than %08X; REFUSED", w.step.ref, w.step.script);
                continue;
            }
            if (!IsEnabled(box) || (box->flags & TESForm::kFormFlags_Deleted))
            {
                LOG_INFO("Areas: %s stepped %s %08X, which is over and done with here", who.c_str(),
                    w.step.in ? "into" : "out of", w.step.ref);
                continue;
            }
            coop::Pose mine;
            if (g_hostIn.count(w.step.ref) && !(GetPose(Player(), mine) && coop::Within(mine, at, kInAreaReach)))
                g_hostIn.erase(w.step.ref);   // left it by a door or a load, which the game doesn't tell
            if (g_hostIn.count(w.step.ref))
            {
                LOG_INFO("Areas: %s stepped %s %08X, where our own player is: nothing to run", who.c_str(),
                    w.step.in ? "into" : "out of", w.step.ref);
                continue;
            }
            AreaRan& ran = g_areasRan[w.step.script];
            ran.player = w.player;
            ran.until = now + kAreaLateMs;
            ran.boxes.insert(w.step.ref);
            g_stepping = true;
            Step(box, w.step.in ? kMarkEnter | kMarkInside : kMarkLeave);
            g_stepping = false;
            LookAtQuestsNow();
            LOG_INFO("Areas: %s stepped %s %08X; ran its script %08X for them", who.c_str(),
                w.step.in ? "into" : "out of", w.step.ref, w.step.script);
        }
        // What an area does some seconds later is in its GameMode block, which the game doesn't run there
        for (auto it = g_areasRan.begin(); it != g_areasRan.end();)
        {
            if (coop::IsDue(now, it->second.until))
            {
                it = g_areasRan.erase(it);
                continue;
            }
            for (uint32_t id : it->second.boxes)
            {
                TESObjectREFR* box = LookupRef(id);
                Script* script = box ? ScriptOf(box) : nullptr;
                if (!script || script->refID != it->first || !IsEnabled(box) ||
                    (box->flags & TESForm::kFormFlags_Deleted) || !InFriendsPlace(box))
                    continue;
                if (!std::exchange(it->second.said, true))
                    LOG_INFO("Areas: %08X's script %08X runs on here while only a friend is there", id, it->first);
                reinterpret_cast<bool(__thiscall*)(TESObjectREFR*)>(addr::kRunRefScript)(box);
            }
            ++it;
        }
    }

#ifdef NVCOOP_LAB
    bool LabStep(uint32_t id, uint32_t events)
    {
        TESObjectREFR* ref = LookupRef(id);
        if (!ref)   // an item's own ID: the one lying near our player
        {
            std::vector<TESObjectREFR*> items;
            ItemsNear(items, 1000);
            for (TESObjectREFR* item : items)
                if (item->baseForm && item->baseForm->refID == id)
                    ref = item;
        }
        if (!ref || !ScriptOf(ref) || !Player())
            return false;
        Step(ref, events);
        return true;
    }
    const ScriptLocal* ValueOf(const ScriptEventList* values, uint32_t index)
    {
        if (values->m_vars)
            for (auto it = values->m_vars->Begin(); !it.End(); ++it)
                if (*it && it->id == index)
                    return *it;
        return nullptr;
    }

    std::string LabRefVars(uint32_t id)
    {
        const TESForm* form = LookupForm(id);
        char one[128];
        if (form && form->typeID == kFormType_TESGlobal)
        {
            std::snprintf(one, sizeof(one), "global %08X value=%.3f", id, static_cast<const TESGlobal*>(form)->data);
            return one;
        }
        bool quest = form && form->typeID == kFormType_TESQuest;
        TESObjectREFR* ref = quest ? nullptr : LookupRef(id);
        const void* extra = ref ? ExtraOf(ref, layout::kExtraScript) : nullptr;
        auto* values = quest ? At<ScriptEventList*>(form, layout::kQuestLocals) :
            extra ? At<ScriptEventList*>(extra, layout::kExtraScriptEventList) : nullptr;
        auto* script = extra ? At<Script*>(extra, layout::kExtraScriptScript) : quest && values ? values->m_script : nullptr;
        if (!script || !values)
            return "no script on it here";
        std::snprintf(one, sizeof(one), "vars %08X health=%.1f", id, Health(Player()));
        std::string out = one;
        for (auto it = script->varList.Begin(); !it.End(); ++it)
            if (const VariableInfo* v = *it)
                if (const ScriptLocal* value = ValueOf(values, v->idx))
                {
                    // a reference is kept as its form's ID in the number's bits
                    std::snprintf(one, sizeof(one), " %s=%.3f/%08X", v->name.m_data ? v->name.m_data : "?", value->data,
                        *reinterpret_cast<const uint32_t*>(&value->data));
                    out += one;
                }
        return out;
    }
#endif
}
