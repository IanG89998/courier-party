// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/game.h"
#include "game/box_answers.h"
#include "game/far_cells.h"
#include "game/gates.h"
#include "game/level_up.h"
#include "game/locks.h"
#include "game/perk_menu.h"
#include "coop/gear_lockers.h"
#include "coop/searches.h"
#include "game/script_vars.h"
#include "coop/activator_uses.h"
#include "coop/empty_caller.h"
#include "coop/host_npcs.h"
#include "coop/trigger_quests.h"
#include "coop/chat.h"
#include "coop/fort_boat.h"
#include "coop/surgery.h"
#include "coop/quests.h"
#include "coop/doctors.h"
#include "coop/player_scenes.h"
#include "coop/talk_log.h"
#include "coop/vats_feel.h"
#include "coop/balance.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <utility>
#include <array>
#include <cctype>
#include <cmath>
#include <mutex>
#include <deque>
#include <functional>
#include <intrin.h>
#include "coop/attack_versions.h"
#include "coop/clock.h"
#include "coop/shot_counter.h"
#include "game/addresses.h"
#include "game/mover.h"
#include "log.h"
#include "nvse/PluginAPI.h"
#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"
#include "nvse/GameProcess.h"
#include <map>
#include <set>
#include <string>
#include "game/internal.h"
#include "game/party_items.h"
#include "game/script_vars.h"

namespace game
{
    coop::GearLockers g_gearLockers;
    uint32_t g_rewardBox = 0, g_rewardQuest = 0;
    std::vector<coop::RewardItem> g_rewardItems;

    bool IsContainerRef(const TESObjectREFR* ref)
    {
        return ref && ref->baseForm && ref->baseForm->typeID == kFormType_TESObjectCONT;
    }

    int PerkRanks(uint32_t perk)
    {
        TESForm* form = LookupForm(perk);
        NVSEArrayVarInterface::Element result;
        if (!g_perkRanks || !form || !Player() ||
            !g_scripts->CallFunction(g_perkRanks, Player(), nullptr, &result, 1, form))
            return -1;
        return static_cast<int>(result.GetNumber());
    }

    namespace
    {
        using Kind = net::PlayerCommandKind;
        bool g_mirroring = false;
        bool g_screenFromHost = false;
        int g_inLine = 0;
        std::vector<net::PlayerCommand> g_playerCommands;
        std::set<const Script*> g_reportedScripts;

        struct Watched
        {
            const char* name;
            Kind kind;
            Cmd_Execute original = nullptr;
            bool kill = false;
            bool popup = false;
            bool weather = false;
            uint32_t params = 0;
        };
        bool g_skipPopups = false;
        std::set<uint32_t> g_popupMessages;
        std::set<uint32_t> g_popupScripts;
        bool g_scriptKill = false;
        bool (*g_hostRunsNpc)(const TESObjectREFR*) = nullptr;
        bool g_labKillHere = false;
        Watched g_watched[] = {
            {"AddItem", Kind::AddItem}, {"AddItemHealthPercent", Kind::AddItem}, {"RemoveItem", Kind::RemoveItem},
            {"RemoveAllItems", Kind::RemoveAllItems}, {"RemoveAllTypedItems", Kind::RemoveAllTypedItems},
            {"EquipItem", Kind::EquipItem}, {"UnequipItem", Kind::UnequipItem}, {"AddPerk", Kind::AddPerk},
            {"RemovePerk", Kind::RemovePerk}, {"AddNote", Kind::AddNote}, {"RemoveNote", Kind::RemoveNote},
            {"ApplyImageSpaceModifier", Kind::AddImageSpaceModifier},
            {"RemoveImageSpaceModifier", Kind::RemoveImageSpaceModifier},
            {"DisablePlayerControls", Kind::DisableControls}, {"EnablePlayerControls", Kind::EnableControls},
            {"CastImmediateOnSelf", Kind::CastOnSelf}, {"AddScriptPackage", Kind::AddPlayerPackage},
            {"RemoveScriptPackage", Kind::RemovePlayerPackage}, {"Kill", Kind::AddItem, nullptr, true},
            {"KillActor", Kind::AddItem, nullptr, true}, {"ShowMessage", Kind::AddItem, nullptr, false, true},
            {"SetWeather", Kind::AddItem, nullptr, false, false, true},
            {"ForceWeather", Kind::AddItem, nullptr, false, false, true},
            {"ReleaseWeatherOverride", Kind::AddItem, nullptr, false, false, true}};

        uint32_t FormIdOf(const TESForm* f) { return f ? f->refID : 0; }
        // A cast command's argument is the spell's magic part, which lies inside the spell's form
        uint32_t SpellIdOf(const void* magic)
        {
            constexpr size_t kMagicInSpell = 0x18;
            if (!magic)
                return 0;
            const auto* form = reinterpret_cast<const TESForm*>(static_cast<const char*>(magic) - kMagicInSpell);
            return LookupForm(form->refID) == form && form->typeID == kFormType_SpellItem ? form->refID : 0;
        }

        bool IsScreenOrControls(Kind k, const TESObjectREFR* on)
        {
            return k == Kind::AddImageSpaceModifier || k == Kind::RemoveImageSpaceModifier || k == Kind::DisableControls ||
                k == Kind::EnableControls ||
                ((k == Kind::AddPlayerPackage || k == Kind::RemovePlayerPackage) && on && on == Player());
        }
        // A screen effect that belongs to one player, in every game: a magic effect on them (Cateye, venom), a quest
        // that runs for each player, an area that starts and ends it as they step in and out
        bool IsOwnScreenEffect(Kind k, const Script* script)
        {
            if ((k != Kind::AddImageSpaceModifier && k != Kind::RemoveImageSpaceModifier) || !script)
                return false;
            return script->info.type == Script::eType_Magic || g_ownQuestScripts.count(script) ||
                (script->info.type == Script::eType_Object && script->data &&
                    coop::IsAreaScript(static_cast<const uint8_t*>(script->data), script->info.dataLength));
        }
        bool TakesAway(Kind k)
        {
            return k == Kind::AddImageSpaceModifier || k == Kind::DisableControls || k == Kind::AddPlayerPackage;
        }

        bool IsWholeInventory(Kind k, const TESObjectREFR* on)
        {
            return (k == Kind::RemoveAllItems || k == Kind::RemoveAllTypedItems) && on && on == Player() && !g_inLine;
        }

        bool g_replayingLine = false;
        TESObjectREFR* g_lineStandIn = nullptr;
        bool IsLineSpeaker(const TESObjectREFR* ref)
        {
            return ref && (ref == Player() || (g_lineStandIn && ref == g_lineStandIn));
        }
        std::vector<net::PlayerCommand> g_replayGiveBacks;
        constexpr size_t kMaxReplayGiveBacks = 8;

        bool WholeInventoryCommand(const Watched& w, ParamInfo* paramInfo, void* scriptData, TESObjectREFR* thisObj,
            Script* scriptObj, ScriptEventList* eventList, UInt32* opcodeOffsetPtr, net::PlayerCommand& c)
        {
            if (w.kind != Kind::RemoveAllItems && w.kind != Kind::RemoveAllTypedItems)
                return false;
            bool typed = w.kind == Kind::RemoveAllTypedItems;
            UInt32 offset = *opcodeOffsetPtr;
            int given = *reinterpret_cast<const UInt16*>(static_cast<const uint8_t*>(scriptData) + offset);
            if (w.params > 8 || given < 1 || given > static_cast<int>(w.params) || given > kMaxWholeArgs[typed])
                return false;
            UInt32 v[8] = {};
            if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &v[0], &v[1], &v[2],
                    &v[3], &v[4], &v[5], &v[6], &v[7]))
                return false;
            TESObjectREFR* player = Player();
            auto* target = reinterpret_cast<TESObjectREFR*>(v[0]);
            c = net::PlayerCommand{};
            if (thisObj && (thisObj == player || (g_replayingLine && IsLineSpeaker(thisObj))) && IsContainerRef(target))
            {
                c.kind = w.kind;
                c.ref = RefId(target);
            }
            else if (target && (target == player || (g_replayingLine && IsLineSpeaker(target))) &&
                IsContainerRef(thisObj))
            {
                c.kind = typed ? Kind::GiveAllTypedItems : Kind::GiveAllItems;
                c.ref = RefId(thisObj);
            }
            else
                return false;
            for (int i = 0; i < 3; ++i)
                c.n[i] = i + 1 < given && (typed || i < 2) ? static_cast<int32_t>(v[i + 1]) : 0;
            if (typed && given >= 5)
                c.form = FormIdOf(reinterpret_cast<TESForm*>(v[4]));
            for (int32_t n : c.n)
                if (n > net::kMaxPlayerCommandNumber || n < -net::kMaxPlayerCommandNumber)
                    return false;
            c.flags = static_cast<uint8_t>(given << net::kCommandArgsShift);
            return true;
        }

        bool ControlSwitches(Kind kind, ParamInfo* paramInfo, void* scriptData, Script* scriptObj,
            ScriptEventList* eventList, UInt32* opcodeOffsetPtr, uint8_t& flags)
        {
            bool off = kind == Kind::DisableControls;
            UInt32 v[7] = {1, 1, 1, 1, off ? 0u : 1u, off ? 0u : 1u, off ? 0u : 1u};
            UInt32 offset = *opcodeOffsetPtr;
            if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &v[0], &v[1], &v[2],
                &v[3], &v[4], &v[5], &v[6]))
                return false;
            flags = 0;
            for (int i = 0; i < 7; ++i)
                if (v[i])
                    flags |= static_cast<uint8_t>(1 << i);
            return true;
        }

        bool Note(const Watched& w, ParamInfo* paramInfo, void* scriptData, TESObjectREFR* thisObj, Script* scriptObj,
            ScriptEventList* eventList, UInt32* opcodeOffsetPtr, net::PlayerCommand& c)
        {
            if (g_mirroring && scriptObj && !g_ourScripts.count(scriptObj) && g_reportedScripts.size() < 256 &&
                g_reportedScripts.insert(scriptObj).second)
                LOG_DEBUG("Scripted: %s from script %08X (type %u)%s", w.name, scriptObj->refID, scriptObj->info.type,
                    g_inLine ? " in a dialogue line" : "");
            if (w.kind == Kind::RemoveAllItems || w.kind == Kind::RemoveAllTypedItems)
            {
                if (!g_mirroring || !scriptObj || g_ourScripts.count(scriptObj) || g_playerCommands.size() >= 128 ||
                    g_replayingLine ||
                    !WholeInventoryCommand(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c))
                    return false;
                if (g_inLine && !(net::IsTakeKind(c.kind) && g_gearLockers.TakenInLine(c.ref)))
                    return false;
                return !net::IsMadeWhilePlaying(c.form) && !net::IsMadeWhilePlaying(c.ref);
            }
            bool anyScript = IsScreenOrControls(w.kind, thisObj);
            if (!g_mirroring || !scriptObj || g_ourScripts.count(scriptObj) || g_playerCommands.size() >= 128 ||
                (!anyScript && (g_inLine || !(scriptObj->info.type == Script::eType_Quest || scriptObj->refID == 0 ||
                    (scriptObj->refID >> 24) == 0xFF))))
                return false;
            TESObjectREFR* player = Player();
            c = net::PlayerCommand{};
            c.kind = w.kind;
            UInt32 offset = *opcodeOffsetPtr;
            TESForm* form = nullptr;
            TESObjectREFR* ref = nullptr;
            UInt32 a = 0, b = 0, d = 0;
            float health = 1;
            switch (w.kind)
            {
            case Kind::AddItem:
            case Kind::RemoveItem:
            {
                a = 1;
                bool withHealth = std::strcmp(w.name, "AddItemHealthPercent") == 0;
                if (thisObj != player || !(withHealth ?
                    g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &health, &b) :
                    g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &b)))
                    return false;
                c.form = FormIdOf(form);
                c.n[0] = static_cast<int32_t>(a);
                c.n[1] = static_cast<int32_t>(b);
                break;
            }
            case Kind::RemoveAllItems:
            case Kind::RemoveAllTypedItems:
            case Kind::GiveAllItems:
            case Kind::GiveAllTypedItems:
                return false;
            case Kind::EquipItem:
            case Kind::UnequipItem:
                if (thisObj != player ||
                    !g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &b))
                    return false;
                c.form = FormIdOf(form);
                c.n[0] = static_cast<int32_t>(a);
                c.n[1] = static_cast<int32_t>(b);
                break;
            case Kind::AddPerk:
            case Kind::RemovePerk:
            case Kind::AddNote:
            case Kind::RemoveNote:
                if (thisObj != player ||
                    !g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a))
                    return false;
                c.form = FormIdOf(form);
                break;
            case Kind::CastOnSelf:
                if (thisObj != player ||
                    !g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a))
                    return false;
                c.form = SpellIdOf(form);
                if (!coop::HealsEveryone(c.form, LoadOrder()))
                    return false;
                break;
            case Kind::AddImageSpaceModifier:
            case Kind::RemoveImageSpaceModifier:
                if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a))
                    return false;
                c.form = FormIdOf(form);
                break;
            case Kind::AddPlayerPackage:
                if (thisObj != player || !g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form))
                    return false;
                c.form = FormIdOf(form);
                break;
            case Kind::RemovePlayerPackage:
                if (thisObj != player)
                    return false;
                break;
            case Kind::DisableControls:
            case Kind::EnableControls:
                if (!ControlSwitches(w.kind, paramInfo, scriptData, scriptObj, eventList, opcodeOffsetPtr, c.flags))
                    return false;
                break;
            }
            if (net::IsMadeWhilePlaying(c.form) || net::IsMadeWhilePlaying(c.ref))
                return false;
            return true;
        }

        void Relay(const Watched& w, const net::PlayerCommand& c)
        {
            LOG_DEBUG("Scripted: friends follow %s %08X %08X", w.name, c.form, c.ref);
            if (net::IsTakeKind(c.kind))
            {
                if (!g_gearLockers.Is(c.ref))
                    LOG_INFO("Scripted: %08X holds our gear now: a gear locker this session", c.ref);
                g_gearLockers.Add(c.ref, false);
                g_gearLockers.Taken(c);
                LOG_INFO("Gear: our gear into locker %08X (%s, %d arguments, keeps %08X); friends do theirs", c.ref,
                    w.name, c.flags >> net::kCommandArgsShift, c.form);
            }
            else if (net::IsWholeInventoryKind(c.kind) && g_gearLockers.Is(c.ref))
            {
                g_gearLockers.GivenBack(c.ref);
                LOG_INFO("Gear: locker %08X gave our gear back (%s); friends get theirs", c.ref, w.name);
            }
            g_playerCommands.push_back(c);
        }

        int g_holdPlayerEffects = 0;
        bool g_friendsPlace = false;
        // once per script and command: a script can ask every frame
        void SayTheirs(const char* command, const Script* script, const char* what)
        {
            static std::set<std::pair<uint32_t, std::string>> s_said;
            uint32_t id = script ? script->refID : 0;
            if (s_said.size() < 256 && s_said.insert({id, command}).second)
                LOG_INFO("Friend's place: %s from script %08X not done to us (only a friend is there)%s", command, id, what);
        }
        const TESObjectREFR* g_ownUseRef = nullptr;
        const ScriptEventList* g_ownAnswerOf = nullptr;   // a friend's: the script that read our answer to a box this frame
        coop::Searches g_searches;   // the host's game
        coop::OwnSearch g_ownSearch;   // a friend's
        uint8_t g_replayPlayer = 0;   // whose use or line runs here now
        std::vector<PlayerCommandFor> g_searchCommands;
        uint8_t g_timedDoorUser = coop::kSearchHost;   // whom the timer lets through
        uint32_t DoorOrBoxScript(const TESObjectREFR* used)   // of its base: a door or an activator, else 0
        {
            const TESForm* base = used ? used->baseForm : nullptr;
            const Script* script = nullptr;
            if (base && base->typeID == kFormType_TESObjectDOOR)
                script = static_cast<const TESObjectDOOR*>(base)->scriptForm.script;
            else if (base && base->typeID == kFormType_TESObjectACTI)
                script = static_cast<const TESObjectACTI*>(base)->scriptable.script;
            return script ? script->refID : 0;
        }
        uint64_t ReadSearchVar(const coop::SearchVar& v)
        {
            std::vector<net::ScriptVar> vars;
            ReadScriptVars(LookupForm(v.form), vars);
            for (const net::ScriptVar& s : vars)
                if (s.var == v.var)
                    return s.bits;
            return 0;
        }
        void WriteSearchVar(const coop::SearchVar& v, uint64_t bits)
        {
            if (!WriteScriptVar(LookupForm(v.form), v.var, bits) && bits)
                LOG_WARN("Gear: no variable %u of %08X here to set", v.var, v.form);
        }
        coop::OwnUseLock g_ownUseLock;
        std::map<const TESObjectREFR*, uint32_t> g_sentByReplay;
        constexpr uint32_t kSentByReplayMs = 60000;
        std::map<const TESObjectREFR*, uint32_t> g_ownUseTalkers;
        constexpr uint32_t kOwnUseTalkerMs = 15000;
        TESObjectREFR* g_ownUseTalkNow = nullptr;
        std::vector<FriendsTalk> g_friendsTalks;
        uint32_t g_ownUseTalkTopic = 0;
        uint32_t g_sceneTalkAt = 0;   // when a scene that holds our player had someone talk to them; 0: none

        uint8_t g_linePlayer = coop::DoctorPatients::kHost;   // whose line is run here
        coop::DoctorPatients g_patients;
        std::vector<PatientCommand> g_patientCommands;
        constexpr size_t kMaxPatientCommands = 32;

        // a script that treats a player: a doctor's, the clinic's timer, or the line that starts one
        bool TreatsPlayers(const Script* script)
        {
            if (!g_mirroring || !script || g_ourScripts.count(script))
                return false;
            for (auto* node = script->refList.Head(); node; node = node->next)
                if (node->data && node->data->form && coop::IsTreatmentQuest(node->data->form->refID))
                    return true;
            return false;
        }

        uint8_t PatientHere(const Script* script, const TESObjectREFR* on)
        {
            if (g_replayingLine)
                return g_linePlayer;
            if (g_inLine)
                return coop::DoctorPatients::kHost;
            return g_patients.PatientOf(on && on != Player() && on != g_lineStandIn ? on->refID : script->refID);
        }

        void ForPatient(uint8_t player, const net::PlayerCommand& c)
        {
            if (g_patientCommands.size() < kMaxPatientCommands)
                g_patientCommands.push_back({player, c});
        }

        // the line running here starts one of the scenes that are its speaker's
        void SceneStarts(const Script* line)
        {
            for (auto* node = line->refList.Head(); node; node = node->next)
                if (uint32_t scene = node->data && node->data->form ? coop::SceneStartedBy(node->data->form->refID) : 0)
                {
                    uint8_t player = g_replayingLine ? g_linePlayer : coop::DoctorPatients::kHost;
                    if (g_patients.PatientOf(scene) != player)
                        LOG_INFO("Scenes: script %08X is %s's now", scene,
                            player == coop::DoctorPatients::kHost ? "our player" : "a friend");
                    g_patients.Said(0, scene, player);
                }
        }

        enum class SceneDo { AsUsual, HereOnly, Theirs, Nothing };
        // What a script does to our player's gear and place, when it's one player's scene. player: whose, for Theirs.
        SceneDo ForScene(const Script* script, const TESObjectREFR* on, bool gear, uint8_t& player)
        {
            if (!script || g_inLine || g_ourScripts.count(script) || !(g_mirroring || g_screenFromHost))
                return SceneDo::AsUsual;
            coop::SceneOf of = coop::SceneOfScript(script->refID);
            if (of == coop::SceneOf::OwnGame)
                return gear ? SceneDo::HereOnly : SceneDo::AsUsual;
            if (of == coop::SceneOf::Everyone || !g_mirroring || !on || on != Player())
                return SceneDo::AsUsual;
            player = g_patients.PatientOf(script->refID);
            if (of == coop::SceneOf::SpeakerHere)
                return !gear ? SceneDo::AsUsual :
                    player == coop::DoctorPatients::kHost ? SceneDo::HereOnly : SceneDo::Nothing;
            return player == coop::DoctorPatients::kHost ? SceneDo::HereOnly : SceneDo::Theirs;
        }

        std::vector<net::PlayerCommand> g_lineCommands;
        constexpr size_t kMaxLineCommands = 32;
        void ToTheirGame(const net::PlayerCommand& c)
        {
            if (g_lineCommands.size() < kMaxLineCommands)
                g_lineCommands.push_back(c);
        }
        // what another player's line has activated, innermost last, and whether it was that player who did
        std::vector<std::pair<const TESObjectREFR*, bool>> g_lineActivated;
        struct LineUse
        {
            net::PlayerCommand command;
            uint32_t until = 0;
        };
        std::vector<LineUse> g_lineUses;
        constexpr size_t kMaxLineUses = 8;
        constexpr uint32_t kLineUseMs = 60000;

        // In a friend's line the host's game runs, "player" is the friend's stand-in (or still our player, in a
        // quest stage's script the line sets): what it does to that player is done in the friend's game instead.
        bool ToLineSpeaker(const Watched& w, ParamInfo* paramInfo, void* scriptData, TESObjectREFR* thisObj,
            Script* scriptObj, ScriptEventList* eventList, UInt32* opcodeOffsetPtr)
        {
            if (!g_replayingLine || !thisObj || !scriptObj || g_ourScripts.count(scriptObj) || w.kill || w.popup ||
                w.weather ||
                !(thisObj == Player() || (g_lineStandIn && thisObj == g_lineStandIn)))
                return false;
            net::PlayerCommand c;
            c.kind = w.kind;
            UInt32 offset = *opcodeOffsetPtr, a = 1, b = 0;
            float health = 1;
            TESForm* form = nullptr;
            switch (w.kind)
            {
            case Kind::AddItem:
            case Kind::RemoveItem:
                if (!(std::strcmp(w.name, "AddItemHealthPercent") == 0 ?
                    g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &health, &b) :
                    g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &b)))
                    return false;
                c.n[0] = static_cast<int32_t>(a);
                c.n[1] = 0;   // not silent: the friend sees what it got or paid
                break;
            case Kind::EquipItem:
            case Kind::UnequipItem:
                a = 0;
                if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a, &b))
                    return false;
                c.n[0] = static_cast<int32_t>(a);
                c.n[1] = static_cast<int32_t>(b);
                break;
            case Kind::AddPerk:
            case Kind::RemovePerk:
            case Kind::AddNote:
            case Kind::RemoveNote:
            case Kind::CastOnSelf:
                if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &a))
                    return false;
                break;
            default:
                return false;
            }
            c.form = w.kind == Kind::CastOnSelf ? SpellIdOf(form) : FormIdOf(form);
            if (!c.form || net::IsMadeWhilePlaying(c.form) || c.n[0] < 0 || c.n[0] > net::kMaxPlayerCommandNumber)
                return false;
            if (w.kind == Kind::RemoveItem && c.n[0] > 0)
            {
                c.n[0] = SpeakersShare(form, c.n[0]);
                if (c.n[0] < 1)
                    return true;   // another player has it and gives it
            }
            else if (w.kind == Kind::RemoveNote)
                SpeakersShare(form, 1);
            if (g_lineCommands.size() < kMaxLineCommands)
                g_lineCommands.push_back(c);
            LOG_INFO("Dialogue: %s %08X x%d on %s in another player's line: done in their game, not here", w.name,
                c.form, c.n[0], thisObj == Player() ? "our player" : "their stand-in");
            return true;
        }

        template <int I>
        bool WatchedCommand(COMMAND_ARGS)
        {
            const Watched& w = g_watched[I];
            if (ToLineSpeaker(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr))
            {
                *result = 0;
                return true;
            }
            if (uint8_t whose = g_mirroring && !w.kill && !w.weather ? AnswerQuestPlayer(scriptObj) : 0)
            {
                net::PlayerCommand c;
                bool theirs = false;
                if (w.popup)
                {
                    UInt32 offset = *opcodeOffsetPtr;
                    TESForm* message = nullptr;
                    float v[9] = {};
                    theirs = w.params <= 10 && g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj,
                        eventList, &message, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) && message;
                    c.kind = Kind::ShowBox;
                    c.form = FormIdOf(message);
                }
                else
                    theirs = Note(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c);
                if (theirs)
                {
                    ForPatient(whose, c);
                    LOG_INFO("Boxes: %s %08X from script %08X is player %u's: done in their game, not here", w.name,
                        c.form, scriptObj->refID, whose);
                    *result = 0;
                    return true;
                }
            }
            if ((w.kind == Kind::RemoveItem || w.kind == Kind::RemoveNote) && g_mirroring && g_inLine &&
                !g_replayingLine && thisObj && thisObj == Player() && scriptObj && !g_ourScripts.count(scriptObj))
            {
                // our own line takes it: what we don't have comes from a player who does
                UInt32 offset = *opcodeOffsetPtr, count = 1, silent = 0;
                TESForm* form = nullptr;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &form, &count,
                    &silent) && form)
                    SpeakersShare(form, w.kind == Kind::RemoveNote ? 1 : static_cast<int32_t>(count));
            }
            if (IsScreenOrControls(w.kind, thisObj) && w.kind != Kind::AddPlayerPackage &&
                w.kind != Kind::RemovePlayerPackage && TreatsPlayers(scriptObj) &&
                !(g_friendsPlace && PatientHere(scriptObj, thisObj) == coop::DoctorPatients::kHost))   // we aren't there
            {
                // the fade and the held controls of a treatment: for the one treated, not for everybody
                uint8_t patient = PatientHere(scriptObj, thisObj);
                if (g_inLine)
                    g_patients.Said(0, coop::kClinicTimerScript, patient);   // the line starts the clinic's timer
                net::PlayerCommand c;
                if (patient == coop::DoctorPatients::kHost || !Note(w, paramInfo, scriptData, thisObj, scriptObj,
                    eventList, opcodeOffsetPtr, c))
                    return w.original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                        opcodeOffsetPtr);
                ForPatient(patient, c);
                *result = 0;
                return true;
            }
            if (g_mirroring && g_inLine && scriptObj && !g_ourScripts.count(scriptObj))
                SceneStarts(scriptObj);
            bool gear = w.kind == Kind::RemoveAllItems || w.kind == Kind::RemoveAllTypedItems;
            if (gear || w.kind == Kind::AddItem || w.kind == Kind::EquipItem)
            {
                uint8_t whose = coop::DoctorPatients::kHost;
                net::PlayerCommand c;
                switch (ForScene(scriptObj, thisObj, gear, whose))
                {
                case SceneDo::AsUsual:
                    break;
                case SceneDo::HereOnly:
                    LOG_INFO("Scenes: %s from script %08X is our player's alone", w.name, scriptObj->refID);
                    return w.original(PASS_COMMAND_ARGS);
                case SceneDo::Theirs:
                    if (!Note(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c))
                        LOG_WARN("Scenes: %s from script %08X couldn't be sent to a friend", w.name, scriptObj->refID);
                    else
                        ForPatient(whose, c);
                    [[fallthrough]];
                case SceneDo::Nothing:
                    LOG_INFO("Scenes: %s from script %08X is a friend's, not our player's", w.name, scriptObj->refID);
                    *result = 0;
                    return true;
                }
            }
            if (g_replayingLine && w.kind == Kind::DisableControls && scriptObj && !g_ourScripts.count(scriptObj))
            {
                // whoever talks is held, not everybody: the script that lets go may run in their game alone
                net::PlayerCommand c;
                if (Note(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c))
                    ToTheirGame(c);
                LOG_INFO("Dialogue: another player's line holds their controls: in their game, not here");
                *result = 0;
                return true;
            }
            coop::UseCommandFacts facts;
            facts.replaying = g_holdPlayerEffects != 0;
            facts.onOurPlayer = !w.popup && !w.weather && thisObj && thisObj == Player();
            facts.screenOrControls = w.weather || (!w.kill && !w.popup && IsScreenOrControls(w.kind, thisObj));
            facts.controls = facts.screenOrControls && (w.kind == Kind::DisableControls || w.kind == Kind::EnableControls);
            facts.opensScreen = w.popup;
            facts.ownUse = g_ownUseRef && thisObj == g_ownUseRef && scriptObj && !g_ourScripts.count(scriptObj) &&
                !g_inLine;
            facts.friendGame = g_screenFromHost;
            facts.kills = w.kill;
            facts.friendsPlace = g_friendsPlace && !w.weather && scriptObj && !g_ourScripts.count(scriptObj) &&
                !IsOwnScreenEffect(w.kind, scriptObj);
            coop::UseCommand use = coop::ForUse(facts);
            if (facts.friendsPlace && !facts.replaying && use != coop::UseCommand::AsUsual)
            {
                net::PlayerCommand c;
                bool send = use == coop::UseCommand::TheirsAlone &&
                    Note(w, paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c);
                if (send)
                    Relay(w, c);
                SayTheirs(w.name, scriptObj, send ? ": sent to them" : "");
                *result = 0;
                return true;
            }
            if (w.popup && g_screenFromHost && scriptObj && !g_ourScripts.count(scriptObj))
            {
                // yes starts the final battle: the host's to answer
                UInt32 offset = *opcodeOffsetPtr;
                TESForm* message = nullptr;
                float v[9] = {};
                if (w.params <= 10 && g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList,
                        &message, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) && message &&
                    std::find(std::begin(ids::kFinalBattleMessages), std::end(ids::kFinalBattleMessages),
                        message->refID) != std::end(ids::kFinalBattleMessages))
                {
                    LOG_INFO("Scripted: the final battle's question %08X not asked here (the host starts it)",
                        message->refID);
                    *result = 0;
                    return true;
                }
            }
            if (use == coop::UseCommand::NotHere)
            {
                LOG_INFO("Activations: %s%s not done (another player's use, replayed here)", w.name,
                    facts.onOurPlayer ? " on our player" : facts.opensScreen ? " (their screen)" : " (their controls)");
                *result = 0;
                return true;
            }
            // a quest that runs for each player: every game does it for its own, so nothing of it goes to the others
            bool ownQuests = !w.kill && thisObj && thisObj == Player() && scriptObj && g_ownQuestScripts.count(scriptObj);
            if (w.weather || ownQuests || IsOwnScreenEffect(w.kind, scriptObj))
                return w.original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
            if (g_holdPlayerEffects && w.kind == Kind::AddPlayerPackage && thisObj && thisObj != Player() &&
                IsActor(thisObj) && g_sentByReplay.size() < 64)
                g_sentByReplay[thisObj] = GetTickCount() + kSentByReplayMs;
            if (use == coop::UseCommand::OursAlone)
            {
                uint8_t switches = 0x0F;
                if (w.kind == Kind::DisableControls)
                    ControlSwitches(w.kind, paramInfo, scriptData, scriptObj, eventList, opcodeOffsetPtr, switches);
                bool done = w.original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
                if (w.kind == Kind::DisableControls && PlayerDisabledControls())
                    g_ownUseLock.Locked(GetTickCount(), switches);
                LOG_INFO("Activations: %s from %08X's script is our own use's: done here, not for the others", w.name,
                    thisObj->refID);
                return done;
            }
            if (g_watched[I].popup && g_replayingLine && scriptObj && !g_ourScripts.count(scriptObj))
            {
                LOG_INFO("Dialogue: %s in another player's line not shown here (their game shows it)", w.name);
                *result = 0;
                return true;
            }
            if (g_watched[I].popup)
            {
                if (g_skipPopups && scriptObj && !g_popupMessages.empty() && g_watched[I].params <= 10)
                {
                    UInt32 offset = *opcodeOffsetPtr;
                    TESForm* message = nullptr;
                    float v[9] = {};
                    if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &message, &v[0],
                            &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) &&
                        message && g_popupMessages.count(message->refID))
                    {
                        LOG_INFO("Popups: the intro box %08X skipped", message->refID);
                        *result = 0;
                        return true;
                    }
                }
                return g_watched[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
            }
            if (g_skipPopups && g_watched[I].kind == Kind::AddItem && scriptObj && thisObj && thisObj == Player() &&
                g_popupScripts.count(scriptObj->refID) && g_pcAddItem && std::strcmp(g_watched[I].name, "AddItem") == 0)
            {
                UInt32 offset = *opcodeOffsetPtr, count = 1, hide = 0;
                TESForm* item = nullptr;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &item, &count, &hide) &&
                    item)
                {
                    g_scripts->CallFunctionAlt(g_pcAddItem, thisObj, 3, item, count, 1u);
                    *result = 1;
                    return true;
                }
            }
            if (g_watched[I].kill)
            {
                // a friend's script killing an NPC the host runs: the host's game runs the same object scripts and
                // decides, and its kill reaches us as the NPC's state. Which NPCs those are is kept on the main thread
                if (g_screenFromHost && thisObj && thisObj != Player() && scriptObj && !g_ourScripts.count(scriptObj) &&
                    !g_labKillHere && g_hostRunsNpc && GetCurrentThreadId() == g_mainThread && g_hostRunsNpc(thisObj))
                {
                    static std::set<std::pair<const Script*, uint32_t>> s_said;
                    if (s_said.size() < 256 && s_said.insert({scriptObj, thisObj->refID}).second)
                        LOG_INFO("Scripted: %s on %s (%08X) from script %08X not done here (the host's game decides "
                            "that)", g_watched[I].name, Name(thisObj), thisObj->refID, scriptObj->refID);
                    *result = 0;
                    return true;
                }
                if (thisObj && thisObj == Player() && scriptObj && !g_ourScripts.count(scriptObj))
                    g_scriptKill = true;
                return g_watched[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
            }
            if (g_screenFromHost && ((IsScreenOrControls(g_watched[I].kind, thisObj) && TakesAway(g_watched[I].kind)) ||
                IsWholeInventory(g_watched[I].kind, thisObj)) && scriptObj && !g_ourScripts.count(scriptObj))
            {
                static std::set<const Script*> s_blocked;
                if (s_blocked.size() < 256 && s_blocked.insert(scriptObj).second)
                    LOG_INFO("Scripted: %s from script %08X not done here (the host's game decides that)",
                        g_watched[I].name, scriptObj->refID);
                *result = 0;
                return true;
            }
            if (g_screenFromHost && g_watched[I].kind == Kind::AddItem && thisObj && g_rewardBox &&
                thisObj->refID == g_rewardBox && scriptObj && !g_ourScripts.count(scriptObj))
            {
                LOG_INFO("Gear: %s into our reward box from script %08X not done (ours is filled once, by us)",
                    g_watched[I].name, scriptObj->refID);
                *result = 0;
                return true;
            }
            net::PlayerCommand c;
            if (g_mirroring && WholeInventoryCommand(g_watched[I], paramInfo, scriptData, thisObj, scriptObj,
                    eventList, opcodeOffsetPtr, c) && coop::SearchPlaceOfLocker(c.ref) >= 0)
            {
                // a search, or its end: the one searched, not every player
                int place = coop::SearchPlaceOfLocker(c.ref);
                bool take = net::IsTakeKind(c.kind);
                uint8_t whose = g_holdPlayerEffects || g_replayingLine ? g_replayPlayer : g_searches.Whose(place);
                LOG_INFO("Gear: %s %s %s's weapons (locker %08X, player %u)", coop::kSearchPlaces[place].where,
                    take ? "takes" : "gives back", whose ? "a friend" : "our player", c.ref, whose);
                g_searches.GearMoved(place, take, GetTickCount(), ReadSearchVar);
                if (whose == coop::kSearchHost)
                    return g_watched[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                        result, opcodeOffsetPtr);
                if (!net::IsMadeWhilePlaying(c.form))
                    g_searchCommands.push_back({whose, c});
                *result = 0;
                return true;
            }
            if (g_holdPlayerEffects && WholeInventoryCommand(g_watched[I], paramInfo, scriptData, thisObj, scriptObj,
                    eventList, opcodeOffsetPtr, c))
            {
                if (coop::SearchPlaceOfLocker(c.ref) < 0 &&   // our own search is only over when we leave
                    g_gearLockers.ForReplayedUse(c) == coop::GearLockers::InReplay::OursAfter &&
                    g_replayGiveBacks.size() < kMaxReplayGiveBacks)
                {
                    g_replayGiveBacks.push_back(c);
                    LOG_INFO("Gear: locker %08X gives back in another player's use: ours too, after the replay",
                        c.ref);
                }
                else
                    LOG_INFO("Gear: %s (container %08X) in another player's use not done to our player (theirs)",
                        g_watched[I].name, c.ref);
                *result = 0;
                return true;
            }
            if (g_replayingLine && WholeInventoryCommand(g_watched[I], paramInfo, scriptData, thisObj, scriptObj,
                    eventList, opcodeOffsetPtr, c))
            {
                // they hand in, or get back, their own gear: in their game, whose copy of the locker holds only theirs
                bool take = net::IsTakeKind(c.kind);
                if (take)
                    g_gearLockers.Add(c.ref, false);
                bool theirs = g_gearLockers.Is(c.ref) && !net::IsMadeWhilePlaying(c.form) &&
                    !net::IsMadeWhilePlaying(c.ref);
                if (theirs)
                    ToTheirGame(c);
                LOG_INFO("Gear: %s (locker %08X) in another player's line: not done to our player, %s",
                    g_watched[I].name, c.ref, theirs ? "done to them in their game" : "nor to them (no gear locker)");
                *result = 0;
                return true;
            }
            bool noted = Note(g_watched[I], paramInfo, scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr, c);
            bool perk = noted && (c.kind == Kind::AddPerk || c.kind == Kind::RemovePerk);
            int ranks = perk ? PerkRanks(c.form) : -1;
            if (noted && !perk)
                Relay(g_watched[I], c);
            bool done = g_watched[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (perk && (ranks < 0 || PerkRanks(c.form) != ranks))
                Relay(g_watched[I], c);
            return done;
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> Wrappers(std::integer_sequence<int, I...>)
        {
            return {&WatchedCommand<I>...};
        }
        constexpr int kWatched = sizeof(g_watched) / sizeof(g_watched[0]);
    }

    namespace
    {
        Cmd_Execute g_playGroupOriginal = nullptr;
        Cmd_Execute g_setDestroyedOriginal = nullptr;
        bool g_watchObjects = false;
        std::vector<ObjectChange> g_objectChanges;
        constexpr size_t kMaxPendingObjectChanges = 256;
        Script* g_setDestroyedScript = nullptr;
        Script* g_damageObjectScript = nullptr;
        Cmd_Execute g_rewardXpOriginal = nullptr;
        std::map<const TESObjectREFR*, uint32_t> g_heldRewards;
        uint32_t g_rewardsHeld = 0;

        bool RewardXpWatched(COMMAND_ARGS)
        {
            if (thisObj && !g_heldRewards.empty())
            {
                uint32_t now = GetTickCount();
                for (auto it = g_heldRewards.begin(); it != g_heldRewards.end();)
                    it = static_cast<int32_t>(now - it->second) >= 0 ? g_heldRewards.erase(it) : std::next(it);
                if (g_heldRewards.count(thisObj))
                {
                    ++g_rewardsHeld;
                    LOG_INFO("Objects: RewardXP from %08X's script not given here (the game that did it gave it, "
                        "shared)", thisObj->refID);
                    *result = 0;
                    return true;
                }
            }
            return g_rewardXpOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }
        std::map<uint32_t, Script*> g_playGroupScripts;

        bool WatchedObject(TESObjectREFR* ref, Script* script)
        {
            return g_watchObjects && ref && script && !g_ourScripts.count(script) && (ref->refID >> 24) != 0xFF &&
                !IsActor(ref) && g_objectChanges.size() < kMaxPendingObjectChanges;
        }

        bool PlayGroupWatched(COMMAND_ARGS)
        {
            UInt32 group = net::kNoAnimGroup, init = 0;
            bool read = false;
            if (WatchedObject(thisObj, scriptObj))
            {
                UInt32 offset = *opcodeOffsetPtr;
                read = g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &group, &init);
            }
            bool done = g_playGroupOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (read && group < net::kAnimGroupCount)
                g_objectChanges.push_back({thisObj->refID, true, static_cast<uint16_t>(group), init != 0,
                    IsDestroyed(thisObj)});
            return done;
        }

        bool SetDestroyedWatched(COMMAND_ARGS)
        {
            bool watched = WatchedObject(thisObj, scriptObj);
            bool done = g_setDestroyedOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                result, opcodeOffsetPtr);
            if (watched)
                g_objectChanges.push_back({thisObj->refID, false, net::kNoAnimGroup, false, IsDestroyed(thisObj)});
            return done;
        }
    }

    bool WatchObjectCommands()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        if (!g_cmdTable || !g_scripts)
            return false;
        auto* play = const_cast<CommandInfo*>(g_cmdTable->GetByName("PlayGroup"));
        auto* destroyed = const_cast<CommandInfo*>(g_cmdTable->GetByName("SetDestroyed"));
        auto* reward = const_cast<CommandInfo*>(g_cmdTable->GetByName("RewardXP"));
        if (!play || !play->execute || !destroyed || !destroyed->execute || !reward || !reward->execute)
        {
            LOG_WARN("Objects: no PlayGroup, SetDestroyed or RewardXP command to watch");
            return false;
        }
        g_rewardXpOriginal = reward->execute;
        reward->execute = &RewardXpWatched;
        g_playGroupOriginal = play->execute;
        play->execute = &PlayGroupWatched;
        g_setDestroyedOriginal = destroyed->execute;
        destroyed->execute = &SetDestroyedWatched;
        s_done = true;
        LOG_INFO("Objects: watching PlayGroup, SetDestroyed and RewardXP");
        return true;
    }

    void WatchObjects(bool on)
    {
        g_watchObjects = on;
        if (!on)
            g_objectChanges.clear();
    }

    std::vector<ObjectChange> TakeObjectChanges()
    {
        return std::move(g_objectChanges);
    }

    bool IsDestroyed(const TESObjectREFR* ref)
    {
        return ref && (ref->flags & layout::kRefDestroyed) != 0;
    }

    void SetDestroyedFlag(TESObjectREFR* ref, bool destroyed)
    {
        if (!g_setDestroyedScript && ref)
            g_setDestroyedScript = Compile("set destroyed", "int iOn\nBegin Function {iOn}\n  SetDestroyed iOn\nEnd\n");
        if (g_setDestroyedScript && ref)
            g_scripts->CallFunctionAlt(g_setDestroyedScript, ref, 1, static_cast<uint32_t>(destroyed ? 1 : 0));
    }

    const char* PlayableGroupName(uint16_t group)
    {
        if (group >= net::kAnimGroupCount)
            return nullptr;
        const char* name = *reinterpret_cast<const char* const*>(addr::kAnimGroupInfos + group * addr::kAnimGroupInfoSize);
        if (!name || !*name)
            return nullptr;
        for (size_t i = 0; name[i]; ++i)
            if (i >= 64 || !(std::isalnum(static_cast<unsigned char>(name[i])) || name[i] == '_'))
                return nullptr;
        return name;
    }

    bool PlayObjectGroup(TESObjectREFR* ref, uint16_t group, bool init)
    {
        const char* name = PlayableGroupName(group);
        if (!ref || !name)
            return false;
        uint32_t key = (static_cast<uint32_t>(group) << 1) | (init ? 1 : 0);
        auto it = g_playGroupScripts.find(key);
        if (it == g_playGroupScripts.end())
            it = g_playGroupScripts.emplace(key, Compile("play group", std::string("Begin Function {}\n  PlayGroup ") +
                name + (init ? " 1" : " 0") + "\nEnd\n")).first;
        if (!it->second)
            return false;
        g_scripts->CallFunctionAlt(it->second, ref, 0);
        return true;
    }

    const void* Model(TESObjectREFR* ref)
    {
        return ref ? ref->GetNiNode() : nullptr;
    }

    float ObjectFullHealth(const TESObjectREFR* ref)
    {
        const TESForm* base = ref ? ref->baseForm : nullptr;
        if (!base || (base->typeID != kFormType_TESObjectACTI && base->typeID != kFormType_BGSTalkingActivator) ||
            !(ref->flags & layout::kRefDestructible))
            return 0;
        const void* data = At<const void*>(base, layout::kActivatorDestructible + layout::kDestructibleData);
        return data ? static_cast<float>(At<uint32_t>(data, layout::kDestructibleHealth)) : 0;
    }

    float ObjectSelfDamage(const TESObjectREFR* ref)
    {
        if (ObjectFullHealth(ref) <= 0)
            return 0;
        const void* data = At<const void*>(ref->baseForm, layout::kActivatorDestructible + layout::kDestructibleData);
        uint8_t count = At<uint8_t>(data, layout::kDestructibleStageCount);
        auto* const* stages = At<const void* const*>(data, layout::kDestructibleStages);
        uint32_t most = 0;
        for (uint8_t i = 0; stages && i < count; ++i)
            if (stages[i] && At<uint32_t>(stages[i], layout::kStageSelfDamage) > most)
                most = At<uint32_t>(stages[i], layout::kStageSelfDamage);
        return static_cast<float>(most);
    }

    float ObjectHealth(const TESObjectREFR* ref)
    {
        float full = ObjectFullHealth(ref);
        if (full <= 0)
            return net::kNoHealth;
        const void* extra = ExtraOf(ref, layout::kExtraObjectHealth);
        if (!extra)
            return full;
        float health = At<float>(extra, layout::kObjectHealthValue);
        return std::isfinite(health) ? (health < 0 ? 0 : health) : full;
    }

    namespace
    {
        bool Activator(uint8_t type, uint8_t)
        {
            return type == kFormType_TESObjectACTI || type == kFormType_BGSTalkingActivator;
        }
    }

    void DestructiblesNear(std::vector<TESObjectREFR*>& out, float range)
    {
        RefsNear(Activator, 0, out, range);
        out.erase(std::remove_if(out.begin(), out.end(), [](TESObjectREFR* r) {
            return ObjectFullHealth(r) <= 0 || (r->refID >> 24) == 0xFF; }), out.end());
    }

    void DamageObjectBy(TESObjectREFR* ref, float damage)
    {
        if (!g_damageObjectScript && ref)
            g_damageObjectScript = Compile("damage object", "float fDamage\nBegin Function {fDamage}\n  DamageObject fDamage\nEnd\n");
        if (g_damageObjectScript && ref && damage > 0)
            g_scripts->CallFunctionAlt(g_damageObjectScript, ref, 1, FloatArg(damage));
    }

    namespace
    {
        bool g_keepActivations = false;
        int g_scriptActivating = 0;
        std::vector<uint32_t> g_activations;
        constexpr size_t kMaxPendingActivations = 16;
        uint32_t g_freedUsers = 0;
#ifdef NVCOOP_LAB
        bool g_useFreedUser = false;
#endif
        uint32_t IdAt(const TESForm* form)   // 0 where nothing can be read
        {
            MEMORY_BASIC_INFORMATION m;
            constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            const auto* id = reinterpret_cast<const char*>(&form->refID);
            if (!VirtualQuery(id, &m, sizeof(m)) || m.State != MEM_COMMIT || !(m.Protect & kReadable) ||
                (m.Protect & PAGE_GUARD) ||
                id + sizeof(UInt32) > static_cast<const char*>(m.BaseAddress) + m.RegionSize)
                return 0;
            __try
            {
                return form->refID;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)   // another thread gave the memory back just now
            {
                return 0;
            }
        }
        // An object remembers who used it, or stepped into it, by address only. Its script can ask much later, when the
        // game has freed that one: reading its ID then crashes (FalloutNV.exe+44E3AA). Then nobody used it.
        void ForgetFreedUser(TESObjectREFR* ref)
        {
            if (!ref)
                return;
            auto* user = reinterpret_cast<TESForm*(__thiscall*)(TESObjectREFR*)>(addr::kGetActionRef)(ref);
            if (!user)
                return;
            const uint32_t id = IdAt(user);
            if (id && LookupForm(id) == user)
                return;
#ifdef NVCOOP_LAB
            if (g_useFreedUser)
                return;
#endif
            reinterpret_cast<void(__thiscall*)(TESObjectREFR*, TESObjectREFR*)>(addr::kSetActionRef)(ref, nullptr);
            if (++g_freedUsers <= 50)
                LOG_WARN("Scripted: %08X's script asks who used it last, and the game has freed them (at %p, %08X "
                    "there now); nobody, then", ref->refID, static_cast<void*>(user), id);
        }
        Cmd_Execute g_activateOriginal = nullptr;
        Cmd_Execute g_moveToOriginal = nullptr;
        Script* g_activateAs = nullptr;

        bool IsActivator(const TESObjectREFR* ref)
        {
            uint8_t type = ref && ref->baseForm ? ref->baseForm->typeID : 0;
            return type == kFormType_TESObjectACTI || type == kFormType_BGSTalkingActivator;
        }

        bool PlainWaterSource(const TESObjectREFR* ref)
        {
            const TESForm* base = ref ? ref->baseForm : nullptr;
            if (!base || base->typeID != kFormType_TESObjectACTI)
                return false;
            const auto* acti = static_cast<const TESObjectACTI*>(base);
            const Script* script = acti->scriptable.script;
            return acti->waterType &&
                !(script && coop::ScriptHasBlock(script->data, script->info.dataLength, coop::kBlockOnActivate));
        }

        bool ScriptedContainerOrDoor(const TESObjectREFR* ref)
        {
            const TESForm* base = ref ? ref->baseForm : nullptr;
            const Script* script = nullptr;
            if (base && base->typeID == kFormType_TESObjectCONT)
                script = static_cast<const TESObjectCONT*>(base)->scriptForm.script;
            else if (base && base->typeID == kFormType_TESObjectDOOR)
                script = static_cast<const TESObjectDOOR*>(base)->scriptForm.script;
            return script && coop::ScriptHasBlock(script->data, script->info.dataLength, coop::kBlockOnActivate);
        }

        bool LockedAgainstPlayer(TESObjectREFR* ref);

        bool DoorTripEnding()
        {
            TESObjectREFR* player = Player();
            void* process = player ? At<void*>(player, layout::kActorProcess) : nullptr;
            if (!process || At<uint32_t>(process, process::kLevel) != 0)
                return false;
            return At<uint32_t>(process, process::kFadeState) == process::kFadeTeleportOut;
        }

        net::HeadingTo g_doorTripTo;
        void NoteDoorUse(TESObjectREFR* ref, TESObjectREFR* who)
        {
            if (!ref || who != Player() || !ref->baseForm || ref->baseForm->typeID != kFormType_TESObjectDOOR ||
                DoorTripEnding())
                return;
            const auto* teleport = static_cast<const ExtraTeleport*>(ExtraOf(ref, kExtraData_Teleport));
            const TESObjectREFR* linked = teleport && teleport->data ? teleport->data->linkedDoor : nullptr;
            if (!linked)
                return;
            const TESObjectCELL* cell = linked->parentCell;
            if (!cell)   // not loaded since the game started: the first trip there
                if (const auto* kept = static_cast<const ExtraPersistentCell*>(ExtraOf(linked, kExtraData_PersistentCell)))
                    cell = kept->persistentCell;
            if (!cell)
            {
                LOG_WARN("Split zones: our player used door %08X, but where its other side %08X is isn't known",
                    ref->refID, linked->refID);
                return;
            }
            g_doorTripTo = {cell->worldSpace ? cell->worldSpace->refID : cell->refID, linked->posX, linked->posY};
            LOG_DEBUG("Split zones: our player used door %08X, to place %08X", ref->refID, g_doorTripTo.space);
        }

        void OnActivate(TESObjectREFR*, void* parameters)
        {
            auto** args = static_cast<void**>(parameters);
            auto* ref = args ? static_cast<TESObjectREFR*>(args[0]) : nullptr;
            auto* who = args ? static_cast<TESObjectREFR*>(args[1]) : nullptr;
            NoteDoorUse(ref, who);
            NoteLockUse(ref, who);
            if (ref && who && who == Player() && !g_holdPlayerEffects)
                UsedGate(ref->refID);
            if (!g_keepActivations || g_scriptActivating || g_holdPlayerEffects || !ref || !who || who != Player() ||
                (ref->refID >> 24) == 0xFF || !(IsActivator(ref) || ScriptedContainerOrDoor(ref)) ||
                LockedAgainstPlayer(ref))
                return;
            if (DoorTripEnding())
            {
                LOG_DEBUG("Activations: %08X activated again as our door trip ends: not a use", ref->refID);
                return;
            }
            g_ownUseRef = ref;
            OwnSearchUse(ref);
            if (PlainWaterSource(ref))
            {
                LOG_DEBUG("Activations: %08X is a water source: our drink, not sent", ref->refID);
                return;
            }
            if (ref->baseForm->typeID != kFormType_BGSTalkingActivator && g_activations.size() < kMaxPendingActivations)
                g_activations.push_back(ref->refID);
        }

        bool LockedAgainstPlayer(TESObjectREFR* ref)
        {
            const void* lock = ExtraOf(ref, layout::kExtraLock);
            auto* data = lock ? *reinterpret_cast<const uint8_t* const*>(static_cast<const char*>(lock) +
                layout::kLockData) : nullptr;
            if (!data || !(data[layout::kLockFlags] & layout::kLockLocked))
                return false;
            auto* key = *reinterpret_cast<TESForm* const*>(data + layout::kLockKey);
            return !(key && ItemCount(Player(), key) > 0);
        }

        struct QuestWatched
        {
            const char* name;
            net::QuestCommandKind kind;
            Cmd_Execute original;
        };
        QuestWatched g_questWatched[] = {
            {"SetStage", net::QuestCommandKind::SetStage, nullptr},
            {"SetObjectiveDisplayed", net::QuestCommandKind::ShowObjective, nullptr},
            {"SetObjectiveCompleted", net::QuestCommandKind::CompleteObjective, nullptr},
            {"CompleteQuest", net::QuestCommandKind::CompleteQuest, nullptr}};
        constexpr int kQuestWatched = sizeof(g_questWatched) / sizeof(g_questWatched[0]);
        std::function<bool(uint32_t)> g_hostRunsQuest;
        std::vector<net::QuestCommand> g_questCommands;
        constexpr size_t kMaxPendingQuestCommands = 32;
        coop::RecentQuestCommands g_sentQuestCommands;
        Script* g_setStageScript = nullptr;

        // The host's game: a doctor's cure that a friend paid for, in the friend's own line or in the doctor's script
        // after it, is done in that friend's game.
        bool CureForFriend(ParamInfo* paramInfo, void* scriptData, TESObjectREFR* thisObj, Script* scriptObj,
            ScriptEventList* eventList, UInt32* opcodeOffsetPtr)
        {
            if (!g_mirroring || !scriptObj || g_ourScripts.count(scriptObj))
                return false;
            uint8_t patient = PatientHere(scriptObj, thisObj);
            if (patient == coop::DoctorPatients::kHost)
                return false;
            UInt32 offset = *opcodeOffsetPtr, stage = 0;
            TESForm* quest = nullptr;
            if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &quest, &stage) ||
                !quest || !coop::IsCureQuest(quest->refID) || stage > 255)
                return false;
            net::PlayerCommand c;
            c.kind = Kind::CureStage;
            c.form = quest->refID;
            c.n[0] = static_cast<int32_t>(stage);
            ForPatient(patient, c);
            LOG_INFO("Doctors: the cure (stage %u) is player %u's: done in their game, not here", stage, patient);
            return true;
        }

        template <int I>
        bool QuestCommandWatched(COMMAND_ARGS)
        {
            const QuestWatched& w = g_questWatched[I];
            auto run = [&] {
                return w.original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
            };
            if (w.kind == net::QuestCommandKind::SetStage && CureForFriend(paramInfo, scriptData, thisObj, scriptObj,
                eventList, opcodeOffsetPtr))
            {
                *result = 0;
                return true;
            }
            if (g_mirroring && InFriendsAnswer())
            {
                OutOfFriendsAnswer everyones;
                return run();
            }
            if (!g_screenFromHost || !g_hostRunsQuest || !scriptObj)
                return run();
            coop::QuestCommandFacts f;
            f.friendGame = true;
            f.oursOrLine = g_ourScripts.count(scriptObj) || g_inLine;
            if (f.oursOrLine)
                return run();
            UInt32 offset = *opcodeOffsetPtr, number = 0, on = 0;
            TESForm* quest = nullptr;
            bool read = w.kind == net::QuestCommandKind::CompleteQuest ?
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &quest) :
                w.kind == net::QuestCommandKind::SetStage ?
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &quest, &number) :
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &quest, &number, &on);
            if (!read || !quest || quest->typeID != kFormType_TESQuest)
                return run();
            f.hostQuest = g_hostRunsQuest(quest->refID);
            f.replaying = g_holdPlayerEffects != 0;
            f.sentAsUse = thisObj && std::find(g_activations.begin(), g_activations.end(), thisObj->refID) !=
                g_activations.end();
            f.hostNpcs = thisObj && HostRunsActor(thisObj);
            f.onActivate = coop::ScriptBlockAt(static_cast<const uint8_t*>(scriptData), scriptObj->info.dataLength,
                *opcodeOffsetPtr) == coop::kBlockOnActivate ||
                coop::IsSurgeryAnswer(scriptObj->refID, quest->refID, w.kind == net::QuestCommandKind::SetStage, number);
            bool answer = f.hostQuest && !f.replaying && InOwnAnswer();   // it goes along with the answer
            switch (answer ? coop::QuestCommandHere::ToHost : coop::ForQuestCommand(f))
            {
            case coop::QuestCommandHere::AsUsual:
                return run();
            case coop::QuestCommandHere::NotHere:
                LOG_INFO("Quests: %s %08X %u %u from script %08X not done here (%s; the host's game decides quests)",
                    w.name, quest->refID, number, on, scriptObj->refID,
                    f.replaying ? "another player's use, replayed" : f.sentAsUse ? "our use, sent whole to the host" :
                    "on an NPC the host runs");
                break;
            case coop::QuestCommandHere::ToHost:
            {
                net::QuestCommand c{w.kind, quest->refID, number, static_cast<uint8_t>(on ? 1 : 0)};
                // what the host checks it against: the script (none of the game's for the console) and what it ran
                // on, when that is a reference placed in the world (not our player, nor one made while playing)
                bool gameScript = scriptObj->refID != 0 && (scriptObj->refID >> 24) != 0xFF;
                c.script = gameScript ? scriptObj->refID : 0;
                c.source = thisObj && thisObj != Player() && (thisObj->refID >> 24) != 0xFF ? thisObj->refID : 0;
                c.onActivate = f.onActivate || answer ? 1 : 0;
                if (w.kind == net::QuestCommandKind::CompleteQuest)
                    c.number = c.on = 0;
                if (w.kind == net::QuestCommandKind::SetStage)
                    c.on = 0;
                bool fits = w.kind == net::QuestCommandKind::SetStage ? number <= 255 :
                    w.kind == net::QuestCommandKind::CompleteQuest || number <= net::kMaxObjectiveIndex;
                if (!fits)
                    LOG_WARN("Quests: %s %08X %u from script %08X: out of range, not sent", w.name, quest->refID,
                        number, scriptObj->refID);
                else if (answer)
                    AddAnswersCommand(c);
                else if (g_questCommands.size() < kMaxPendingQuestCommands &&
                    g_sentQuestCommands.ShouldSend(static_cast<uint8_t>(c.kind), c.quest, c.number, c.on,
                        GetTickCount()))
                {
                    g_questCommands.push_back(c);
                    LOG_INFO("Quests: %s %08X %u %u from script %08X on %08X (ours) sent to the host, not done here",
                        w.name, quest->refID, c.number, c.on, scriptObj->refID, c.source);
                }
                break;
            }
            }
            *result = 0;
            return true;
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> QuestWrappers(std::integer_sequence<int, I...>)
        {
            return {&QuestCommandWatched<I>...};
        }

        // a friend's line that puts "player" in a faction (or takes it out): the friend's stand-in here, so our
        // NPCs treat that player as the faction does, and the friend's own player in its game
        struct FactionWatched
        {
            const char* name;
            Cmd_Execute original;
        };
        FactionWatched g_factionWatched[] = {{"AddToFaction", nullptr}, {"RemoveFromFaction", nullptr},
            {"SetFactionRank", nullptr}};
        constexpr int kFactionWatched = sizeof(g_factionWatched) / sizeof(g_factionWatched[0]);

        template <int I>
        bool FactionCommandWatched(COMMAND_ARGS)
        {
            const FactionWatched& w = g_factionWatched[I];
            auto run = [&] {
                return w.original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                    opcodeOffsetPtr);
            };
            if (!g_replayingLine || !thisObj || !scriptObj || g_ourScripts.count(scriptObj) ||
                !(thisObj == Player() || (g_lineStandIn && thisObj == g_lineStandIn)))
                return run();
            UInt32 offset = *opcodeOffsetPtr, rank = 0;
            TESForm* faction = nullptr;
            bool remove = I == 1;
            if (!(remove ? g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &faction) :
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &faction, &rank)) ||
                !faction || faction->typeID != kFormType_TESFaction || net::IsMadeWhilePlaying(faction->refID))
                return run();
            net::PlayerCommand c;
            c.kind = Kind::SetFactionRank;
            c.form = faction->refID;
            c.n[0] = remove ? -1 : static_cast<int32_t>(rank > 127 ? 127 : rank);
            if (g_lineCommands.size() < kMaxLineCommands)
                g_lineCommands.push_back(c);
            LOG_INFO("Dialogue: %s %08X %d on %s in another player's line: theirs, in their game too", w.name,
                c.form, c.n[0], thisObj == Player() ? "our player (not done to ours)" : "their stand-in");
            if (thisObj == Player())
            {
                *result = 0;
                return true;
            }
            return run();
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> FactionWrappers(std::integer_sequence<int, I...>)
        {
            return {&FactionCommandWatched<I>...};
        }

        // ResetHealth and RestoreActorValue on "player" in a doctor's script or a friend's line, when the one treated is
        // a friend: done in their game. A null value is ResetHealth.
        bool CureValueForFriend(const UInt32* value, float amount, TESObjectREFR* thisObj, Script* scriptObj)
        {
            if (!g_mirroring || !thisObj || !scriptObj || g_ourScripts.count(scriptObj) || !IsLineSpeaker(thisObj) ||
                !(g_replayingLine || TreatsPlayers(scriptObj)))
                return false;
            uint8_t patient = PatientHere(scriptObj, thisObj);
            const char* name = value ? coop::CurableValue(static_cast<int32_t>(*value)) : "all health";
            if (patient == coop::DoctorPatients::kHost || !name || (value && !(amount >= 1)))
                return false;
            net::PlayerCommand c;
            c.kind = Kind::CureValue;
            c.n[0] = value ? static_cast<int32_t>(*value) : -1;
            c.n[1] = value ? static_cast<int32_t>((std::min)(amount, static_cast<float>(net::kMaxPlayerCommandNumber))) : 0;
            ForPatient(patient, c);
            LOG_INFO("Doctors: the cure (%s) is player %u's: done in their game, not here", name, patient);
            return true;
        }

        Cmd_Execute g_resetHealthOriginal = nullptr;
        bool ResetHealthWatched(COMMAND_ARGS)
        {
            if (!CureValueForFriend(nullptr, 0, thisObj, scriptObj))
                return g_resetHealthOriginal(PASS_COMMAND_ARGS);
            *result = 0;
            return true;
        }

        // health a friend's line restores or takes: theirs, not their stand-in's
        Cmd_Execute g_restoreValueOriginal = nullptr, g_damageValueOriginal = nullptr;
        bool HealthToLineSpeaker(bool restore, COMMAND_ARGS)
        {
            constexpr UInt32 kHealth = 16;
            UInt32 offset = *opcodeOffsetPtr, value = 0;
            float amount = 0;
            if (g_replayingLine && IsLineSpeaker(thisObj) && scriptObj && !g_ourScripts.count(scriptObj) &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &value, &amount) &&
                value == kHealth && amount > 0 && amount <= net::kMaxPlayerCommandNumber)
            {
                net::PlayerCommand c;
                c.kind = Kind::ChangeHealth;
                c.n[0] = static_cast<int32_t>(restore ? amount : -amount);
                ToTheirGame(c);
                LOG_INFO("Dialogue: another player's line changes their health by %d: in their game", c.n[0]);
                *result = 0;
                return true;
            }
            return (restore ? g_restoreValueOriginal : g_damageValueOriginal)(PASS_COMMAND_ARGS);
        }
        bool RestoreValueWatched(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr, value = 0;
            float amount = 0;
            if (g_mirroring && thisObj && scriptObj && IsLineSpeaker(thisObj) &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &value, &amount) &&
                CureValueForFriend(&value, amount, thisObj, scriptObj))
            {
                *result = 0;
                return true;
            }
            return HealthToLineSpeaker(true, PASS_COMMAND_ARGS);
        }
        bool DamageValueWatched(COMMAND_ARGS) { return HealthToLineSpeaker(false, PASS_COMMAND_ARGS); }

        // a topic made known by a script here is known to every player
        Cmd_Execute g_addTopicOriginal = nullptr;
        bool AddTopicWatched(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            TESForm* topic = nullptr;
            if (g_mirroring && scriptObj && !g_ourScripts.count(scriptObj) && g_playerCommands.size() < 128 &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &topic) && topic &&
                topic->typeID == kFormType_TESTopic && !net::IsMadeWhilePlaying(topic->refID))
            {
                net::PlayerCommand c;
                c.kind = Kind::AddTopic;
                c.form = topic->refID;
                g_playerCommands.push_back(c);
            }
            return g_addTopicOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        bool ActivateWatched(COMMAND_ARGS)
        {
            if (g_mirroring && g_timedDoorUser != coop::kSearchHost && thisObj && scriptObj &&
                scriptObj->refID == coop::kTimerScript && DoorOrBoxScript(thisObj) == coop::kTimedDoorScript)
            {
                net::PlayerCommand c;
                c.kind = Kind::UseRef;
                c.ref = thisObj->refID;
                g_searchCommands.push_back({g_timedDoorUser, c});
                LOG_INFO("Activations: %08X's timer lets player %u through, in their game, not ours", thisObj->refID,
                    g_timedDoorUser);
                g_timedDoorUser = coop::kSearchHost;
                *result = 0;
                return true;
            }
            if (g_holdPlayerEffects && thisObj && !(scriptObj && g_ourScripts.count(scriptObj)) &&
                (!thisObj->baseForm || thisObj->baseForm->typeID != kFormType_TESObjectACTI))
            {
                LOG_INFO("Activations: %08X's Activate not done (another player's use, replayed here; not an activator)",
                    thisObj->refID);
                *result = 0;
                return true;
            }
            bool pushed = false;
            if (g_replayingLine && thisObj && scriptObj && !g_ourScripts.count(scriptObj))
            {
                UInt32 offset = *opcodeOffsetPtr, runScript = 0;
                TESObjectREFR* by = nullptr;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &by, &runScript))
                {
                    // without a player or NPC named, it's whoever activated this
                    bool again = !by && !g_lineActivated.empty() && g_lineActivated.back().first == thisObj;
                    coop::LineActivateFacts f;
                    f.othersLine = true;
                    f.byThem = by ? IsLineSpeaker(by) : again && g_lineActivated.back().second;
                    f.runsScript = by && runScript && (IsActivator(thisObj) || ScriptedContainerOrDoor(thisObj));
                    f.activator = IsActivator(thisObj);
                    if (coop::ForLineActivate(f) == coop::LineActivate::InTheirGame)
                    {
                        net::PlayerCommand c;
                        c.kind = Kind::UseRef;
                        c.ref = RefId(thisObj);
                        bool sent = !net::IsMadeWhilePlaying(c.ref) && c.ref != 0x14;
                        if (sent)
                            ToTheirGame(c);
                        LOG_INFO("Dialogue: %08X's Activate by the player whose line this is: %s, not here",
                            thisObj->refID, sent ? "done in their game" : "it's only in ours");
                        *result = 0;
                        return true;
                    }
                    g_lineActivated.push_back({thisObj, f.byThem});
                    pushed = true;
                }
            }
            ForgetFreedUser(thisObj);   // without anyone named, the game passes on who used it
            ++g_scriptActivating;
            bool done = g_activateOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            --g_scriptActivating;
            if (pushed)
                g_lineActivated.pop_back();
            return done;
        }

        // In a script another player's line set off, their stand-in used it: to the script that's the player
        Cmd_Execute g_isActionRefOriginal = nullptr, g_getActionRefOriginal = nullptr;
        bool UsedByLineSpeaker(const TESObjectREFR* ref)
        {
            return g_replayingLine && ref && !g_lineActivated.empty() && g_lineActivated.back().first == ref &&
                g_lineActivated.back().second;
        }
        bool IsActionRefWatched(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            bool done = g_isActionRefOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            TESObjectREFR* who = nullptr;
            if (*result && GateHoldsUse(thisObj))   // everyone has to be there first
            {
                *result = 0;
                return done;
            }
            if (*result == 0 && UsedByLineSpeaker(thisObj) &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &who) &&
                IsLineSpeaker(who))
                *result = 1;
            return done;
        }
        bool GetActionRefWatched(COMMAND_ARGS)
        {
            ForgetFreedUser(thisObj);
            bool done = g_getActionRefOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                result, opcodeOffsetPtr);
            if (UsedByLineSpeaker(thisObj) && Player())
                *reinterpret_cast<UInt32*>(result) = Player()->refID;
            return done;
        }

        std::atomic<bool> g_enemiesOnUs{false}, g_weAreDown{false};
        Cmd_Execute g_isInCombatOriginal = nullptr;
        bool IsInCombatWatched(COMMAND_ARGS)
        {
            bool done = g_isInCombatOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (thisObj && thisObj == Player() && scriptObj && g_ownQuestScripts.count(scriptObj))
                *result = coop::InCombatForOwnQuest(*result != 0, g_enemiesOnUs.load(std::memory_order_relaxed),
                    g_weAreDown.load(std::memory_order_relaxed)) ? 1 : 0;
            return done;
        }

        struct SaveCommand
        {
            const char* name;
            Cmd_Execute original = nullptr;
        };
        SaveCommand g_saveCommands[] = {{"SystemSave"}, {"AutoSave"}};
        template <int I>
        bool SaveWatched(COMMAND_ARGS)
        {
            if (g_friendsPlace && scriptObj && !g_ourScripts.count(scriptObj))
            {
                SayTheirs(g_saveCommands[I].name, scriptObj, "");
                *result = 0;
                return true;
            }
            return g_saveCommands[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                result, opcodeOffsetPtr);
        }

        coop::FortBoat g_boat;
        std::function<bool(uint8_t, coop::Pose&)> g_boatPoseOf;
        std::function<uint8_t(uint32_t)> g_boatLeaderOf;
        Cmd_Execute g_startQuestOriginal = nullptr, g_sameCellOriginal = nullptr;

        bool BoatScript(const Script* script)
        {
            return g_mirroring && script && script->refID == coop::FortBoat::kScript;
        }

        // Whoever takes the boat goes alone, as through a door
        void GoesByBoat(uint32_t end)
        {
            if (!coop::FortBoat::IsEnd(end))
                return;
            const auto to = coop::FortBoat::SpotOf(end);
            g_doorTripTo = {to.space, to.x, to.y};
            LOG_INFO("Boat: we go to %08X; the others stay", end);
        }

        bool StartQuestWatched(COMMAND_ARGS)
        {
            UInt32 offset = *opcodeOffsetPtr;
            TESForm* quest = nullptr;
            if ((g_mirroring || g_screenFromHost) && scriptObj &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &quest) && quest &&
                quest->refID == coop::FortBoat::kQuest)
            {
                if (g_screenFromHost)
                {
                    LOG_INFO("Boat: not started here; the host's game does, and sends us across");
                    *result = 0;
                    return true;
                }
                uint8_t player = g_holdPlayerEffects || g_replayingLine ? g_replayPlayer : 0;
                coop::Pose at;
                if (player ? !g_boatPoseOf || !g_boatPoseOf(player, at) : !GetPose(Player(), at))
                {
                    LOG_WARN("Boat: we don't know where player %u is; not started", player);
                    *result = 0;
                    return true;
                }
                g_boat.Taken(player, at.x, at.y);
                LOG_INFO("Boat: player %u takes it from %s; the others stay", player,
                    g_boat.FromCove() ? "Cottonwood Cove" : "the Fort");
            }
            if (g_mirroring && scriptObj && InFriendsAnswer() &&
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &(offset = *opcodeOffsetPtr), scriptObj, eventList, &quest))
                AnswerStartsQuest(quest);
            return g_startQuestOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        // The boat's script asks whether the player is in the boat's cell, to know which way it goes
        bool SameCellWatched(COMMAND_ARGS)
        {
            bool done = g_sameCellOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (BoatScript(scriptObj) && thisObj && thisObj == Player())
                *result = g_boat.FromCove() ? 1 : 0;
            return done;
        }

        // Whether a move in the boat's script has been dealt with (true) or is the game's to do
        bool BoatMoves(const TESObjectREFR* who, TESObjectREFR* to)
        {
            if (who != Player())
            {
                if (g_boat.GoesAlong(RefId(who), g_boatLeaderOf ? g_boatLeaderOf(RefId(who)) : 0))
                    return false;
                LOG_INFO("Boat: %s (%08X) stays: it follows someone else", Name(who), RefId(who));
                return true;
            }
            if (!g_boat.Player())
            {
                GoesByBoat(RefId(to));
                return false;
            }
            net::PlayerCommand c;
            c.kind = Kind::MoveToRef;
            c.ref = RefId(to);
            ForPatient(g_boat.Player(), c);
            LOG_INFO("Boat: player %u goes to %08X in their own game; we stay", g_boat.Player(), c.ref);
            return true;
        }

        bool g_emptyMoveGuard = true;
        const void* EventListOf(const TESObjectREFR* ref)
        {
            const void* extra = ref ? ExtraOf(ref, layout::kExtraScript) : nullptr;
            return extra ? *reinterpret_cast<const void* const*>(static_cast<const char*>(extra) +
                layout::kExtraScriptEventList) : nullptr;
        }

        // A line called on a variable that is empty is run on the script's own object by the game (0x5E0FE8). The gates on
        // the Strip move street robots that way: with none set in this game, the gate itself went, for good
        bool MovesItselfByMistake(const char* command, const void* scriptData, const TESObjectREFR* thisObj,
            Script* script, const ScriptEventList* eventList, const UInt32* offset)
        {
            if (!g_emptyMoveGuard || !thisObj || !script || !eventList || eventList != EventListOf(thisObj))
                return false;
            uint16_t caller = coop::LineCaller(static_cast<const uint8_t*>(scriptData), offset ? *offset : 0);
            if (!caller)
                return false;
            uint32_t at = 0;
            for (auto* node = script->refList.Head(); node; node = node->next)
                if (++at == caller)
                {
                    if (!node->data || !node->data->varIdx || node->data->form)
                        return false;
                    LOG_INFO("Scripts: %s in script %08X is for a variable that is empty; %08X not moved in its place",
                        command, script->refID, thisObj->refID);
                    return true;
                }
            return false;
        }

        Cmd_Execute g_moveFadeOriginal = nullptr;
        bool MoveWithFadeWatched(COMMAND_ARGS)
        {
            if (MovesItselfByMistake("MoveToMarkerWithFade", scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr))
            {
                *result = 0;
                return true;
            }
            return g_moveFadeOriginal(PASS_COMMAND_ARGS);
        }

        bool MoveToWatched(COMMAND_ARGS)
        {
            if (MovesItselfByMistake("MoveTo", scriptData, thisObj, scriptObj, eventList, opcodeOffsetPtr))
            {
                *result = 0;
                return true;
            }
            if (BoatScript(scriptObj) && thisObj)
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* to = nullptr;
                float x = 0, y = 0, z = 0;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &to, &x, &y, &z) &&
                    to && BoatMoves(thisObj, to))
                {
                    *result = 0;
                    return true;
                }
            }
            uint8_t whose = coop::DoctorPatients::kHost;
            if (ForScene(scriptObj, thisObj, false, whose) == SceneDo::Theirs)
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* to = nullptr;
                float x = 0, y = 0, z = 0;
                net::PlayerCommand c;
                c.kind = Kind::MoveToRef;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &to, &x, &y, &z))
                    c.ref = RefId(to);
                bool sent = c.ref && !net::IsMadeWhilePlaying(c.ref) && c.ref != 0x14;
                if (sent)
                    ForPatient(whose, c);
                LOG_INFO("Scenes: MoveTo %08X from script %08X is a friend's: %s", c.ref, scriptObj->refID,
                    sent ? "done in their game" : "nowhere their game knows");
                *result = 0;
                return true;
            }
            if (g_friendsPlace && !g_holdPlayerEffects && thisObj && thisObj == Player() && scriptObj &&
                !g_ourScripts.count(scriptObj))
            {
                SayTheirs("MoveTo", scriptObj, ": their game moves them");
                *result = 0;
                return true;
            }
            if (g_holdPlayerEffects && FollowsMovedFriend(thisObj))
            {
                LOG_INFO("Boxes: %s (%08X) stays: the friend goes alone", Name(thisObj), RefId(thisObj));
                *result = 0;
                return true;
            }
            if (g_holdPlayerEffects && thisObj && thisObj == Player())
            {
                LOG_INFO("Activations: MoveTo on our player not done (another player's use, replayed here)");
                *result = 0;
                return true;
            }
            if (g_replayingLine && IsLineSpeaker(thisObj) && scriptObj && !g_ourScripts.count(scriptObj))
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* to = nullptr;
                float x = 0, y = 0, z = 0;
                net::PlayerCommand c;
                c.kind = Kind::MoveToRef;
                if (g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &to, &x, &y, &z))
                    c.ref = RefId(to);
                bool sent = c.ref && !net::IsMadeWhilePlaying(c.ref) && c.ref != 0x14;
                if (sent)
                    ToTheirGame(c);
                LOG_INFO("Dialogue: MoveTo %08X of the player whose line this is: %s, not here", c.ref,
                    sent ? "done in their game" : "nowhere their game knows");
                *result = 0;
                return true;
            }
            return g_moveToOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
        }

        Cmd_Execute g_startConversationOriginal = nullptr;
        Cmd_Execute g_buttonPressedOriginal = nullptr;
        bool ButtonPressedWatched(COMMAND_ARGS)
        {
            if (AnswerButton(eventList, result))
                return true;
            bool done = g_buttonPressedOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList, result,
                opcodeOffsetPtr);
            if (g_screenFromHost && eventList && result && *result >= 0 && !(scriptObj && g_ourScripts.count(scriptObj)))
                g_ownAnswerOf = eventList;
            if (result && *result >= 0 && !(scriptObj && g_ourScripts.count(scriptObj)))
                ButtonRead(thisObj, eventList, static_cast<int>(*result));
            return done;
        }

        bool StartConversationWatched(COMMAND_ARGS)
        {
            bool ownUse = g_ownUseRef && !g_inLine && !(scriptObj && g_ourScripts.count(scriptObj)) &&
                (containingObj == g_ownUseRef || (eventList && eventList == EventListOf(g_ownUseRef)));
            if (!ownUse && g_ownAnswerOf && eventList == g_ownAnswerOf && !g_inLine)
            {
                // the box came with our use, the answer frames later; only the friend's game knows it
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* target = nullptr;
                TESForm* topic = nullptr;
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &target, &topic);
                ownUse = target && target == Player();
            }
            switch (thisObj ? coop::ForUseConversation(g_holdPlayerEffects != 0, ownUse) : coop::UseCommand::AsUsual)
            {
            case coop::UseCommand::NotHere:
                LOG_INFO("Activations: %08X's StartConversation not done (another player's use, replayed here: their "
                    "conversation)", thisObj->refID);
                *result = 0;
                return true;
            case coop::UseCommand::OursAlone:
                if (g_ownUseTalkers.size() < 16)
                    g_ownUseTalkers[thisObj] = GetTickCount() + kOwnUseTalkerMs;
                LOG_INFO("Activations: %08X starts a conversation from our own %s of %08X: ours%s", thisObj->refID,
                    g_ownUseRef ? "use" : "answer to the box", g_ownUseRef ? g_ownUseRef->refID : scriptObj ? scriptObj->refID : 0, g_screenFromHost ? " (opened where it stands)" : "");
                if (g_screenFromHost)
                {
                    UInt32 offset = *opcodeOffsetPtr;
                    TESObjectREFR* target = nullptr;
                    TESForm* topic = nullptr;
                    if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &target, &topic))
                        topic = nullptr;
                    g_ownUseTalkNow = thisObj;
                    g_ownUseTalkTopic = coop::OwnTopic(FormIdOf(topic), topic && topic->typeID == kFormType_TESTopic);
                    *result = 1;
                    return true;
                }
                break;
            case coop::UseCommand::AsUsual:
                break;
            }
            if (thisObj && g_screenFromHost && scriptObj && scriptObj->refID == coop::kIntercomDoor &&
                PlayerDisabledControls())
            {
                g_sceneTalkAt = GetTickCount() | 1;
                LOG_INFO("Scenes: %08X talks to us, whom it holds: our conversation", thisObj->refID);
            }
            if (thisObj && g_replayingLine && !(scriptObj && g_ourScripts.count(scriptObj)))
            {
                LOG_INFO("Dialogue: %08X's StartConversation not done (another player's line, run here: their "
                    "conversation)", thisObj->refID);
                *result = 0;
                return true;
            }
            if (thisObj && !g_sentByReplay.empty())
            {
                uint32_t now = GetTickCount();
                for (auto it = g_sentByReplay.begin(); it != g_sentByReplay.end();)
                    it = coop::IsDue(now, it->second) ? g_sentByReplay.erase(it) : std::next(it);
                auto it = g_sentByReplay.find(thisObj);
                if (it != g_sentByReplay.end())
                {
                    g_sentByReplay.erase(it);
                    LOG_INFO("Activations: %08X's StartConversation not done (it follows another player's use, "
                        "replayed here: their conversation)", thisObj->refID);
                    *result = 0;
                    return true;
                }
            }
            if (g_friendsPlace && thisObj && IsActor(thisObj) && scriptObj && !g_ourScripts.count(scriptObj))
            {
                UInt32 offset = *opcodeOffsetPtr;
                TESObjectREFR* target = nullptr;
                TESForm* topic = nullptr;
                g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &target, &topic);
                if (target && target == Player())
                {
                    if (g_friendsTalks.size() < 16)
                        g_friendsTalks.push_back({thisObj->refID, coop::OwnTopic(FormIdOf(topic),
                            topic && topic->typeID == kFormType_TESTopic),
                            TreatsPlayers(scriptObj) ? PatientHere(scriptObj, thisObj) : coop::DoctorPatients::kHost});
                    *result = 1;
                    return true;
                }
            }
            return g_startConversationOriginal(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                result, opcodeOffsetPtr);
        }

        struct MenuCommand
        {
            const char* name = nullptr;
            Cmd_Execute original = nullptr;
        };
        constexpr int kMenuCommands = static_cast<int>(std::size(opcodes::kOpensScreen) +
            std::size(opcodes::kOpensScreenToo));
        MenuCommand g_menuCommands[kMenuCommands];

        template <int I>
        bool MenuCommandWatched(COMMAND_ARGS)
        {
            if (g_friendsPlace && !g_holdPlayerEffects && scriptObj && !g_ourScripts.count(scriptObj))
            {
                SayTheirs(g_menuCommands[I].name, scriptObj, "");
                *result = 0;
                return true;
            }
            if (g_holdPlayerEffects || (g_replayingLine && !(scriptObj && g_ourScripts.count(scriptObj))))
            {
                LOG_INFO("%s: %s not done (another player's %s, run here: their screen)", g_holdPlayerEffects ?
                    "Activations" : "Dialogue", g_menuCommands[I].name, g_holdPlayerEffects ? "use" : "line");
                *result = 0;
                return true;
            }
            return g_menuCommands[I].original(paramInfo, scriptData, thisObj, containingObj, scriptObj, eventList,
                result, opcodeOffsetPtr);
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> MenuWrappers(std::integer_sequence<int, I...>)
        {
            return {&MenuCommandWatched<I>...};
        }
    }

    void TellOwnQuests(bool enemies, bool down)
    {
        g_enemiesOnUs.store(enemies, std::memory_order_relaxed);
        g_weAreDown.store(down, std::memory_order_relaxed);
    }

    bool WatchActivations()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        if (!g_cmdTable || !g_events)
            return false;
        auto* activate = const_cast<CommandInfo*>(g_cmdTable->GetByName("Activate"));
        auto* moveTo = const_cast<CommandInfo*>(g_cmdTable->GetByName("MoveTo"));
        if (!activate || !activate->execute || !moveTo || !moveTo->execute ||
            !g_events->SetNativeEventHandler("OnActivate", OnActivate))
        {
            LOG_WARN("Activations: no Activate or MoveTo command, or no OnActivate event");
            return false;
        }
        g_activateOriginal = activate->execute;
        activate->execute = &ActivateWatched;
        g_moveToOriginal = moveTo->execute;
        moveTo->execute = &MoveToWatched;
        if (auto* fade = const_cast<CommandInfo*>(g_cmdTable->GetByName("MoveToMarkerWithFade")); fade && fade->execute)
        {
            g_moveFadeOriginal = fade->execute;
            fade->execute = &MoveWithFadeWatched;
        }
        else
            LOG_WARN("Scripts: no MoveToMarkerWithFade command; the gates on the Strip may move away");
        static constexpr Cmd_Execute kSaveWrappers[] = {&SaveWatched<0>, &SaveWatched<1>};
        for (int i = 0; i < 2; ++i)
            if (auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName(g_saveCommands[i].name)); c && c->execute)
            {
                g_saveCommands[i].original = c->execute;
                c->execute = kSaveWrappers[i];
            }
            else
                LOG_WARN("Friend's place: no %s command; a script where only a friend is may save our game",
                    g_saveCommands[i].name);
        if (auto* talk = const_cast<CommandInfo*>(g_cmdTable->GetByName("StartConversation")); talk && talk->execute)
        {
            g_startConversationOriginal = talk->execute;
            talk->execute = &StartConversationWatched;
            if (auto* button = const_cast<CommandInfo*>(g_cmdTable->GetByName("GetButtonPressed")); button && button->execute)
            {
                g_buttonPressedOriginal = button->execute;
                button->execute = &ButtonPressedWatched;
            }
            else
                LOG_WARN("Activations: no GetButtonPressed command; a talk after a friend's answer to a box may not open");
        }
        else
            LOG_WARN("Activations: no StartConversation command; a replayed use's conversation may start here");
        auto* startQuest = const_cast<CommandInfo*>(g_cmdTable->GetByName("StartQuest"));
        auto* sameCell = const_cast<CommandInfo*>(g_cmdTable->GetByName("GetInSameCell"));
        if (startQuest && startQuest->execute && sameCell && sameCell->execute)
        {
            g_startQuestOriginal = startQuest->execute;
            startQuest->execute = &StartQuestWatched;
            g_sameCellOriginal = sameCell->execute;
            sameCell->execute = &SameCellWatched;
        }
        else
            LOG_WARN("Boat: no StartQuest or GetInSameCell; the boat to the Fort takes the host, whoever asks for it");
        if (auto* fights = const_cast<CommandInfo*>(g_cmdTable->GetByName("IsInCombat")); fights && fights->execute)
        {
            g_isInCombatOriginal = fights->execute;
            fights->execute = &IsInCombatWatched;
        }
        else
            LOG_WARN("Quests: no IsInCombat; a friend's stealth suit and auto-inject stimpaks don't help in a fight");
        auto* isAction = const_cast<CommandInfo*>(g_cmdTable->GetByName("IsActionRef"));
        auto* getAction = const_cast<CommandInfo*>(g_cmdTable->GetByName("GetActionRef"));
        if (isAction && isAction->execute && getAction && getAction->execute)
        {
            g_isActionRefOriginal = isAction->execute;
            isAction->execute = &IsActionRefWatched;
            g_getActionRefOriginal = getAction->execute;
            getAction->execute = &GetActionRefWatched;
        }
        else
            LOG_WARN("Dialogue: no IsActionRef or GetActionRef; what a friend's line activates may not know who did");
        static constexpr auto kQuestWrappers = QuestWrappers(std::make_integer_sequence<int, kQuestWatched>{});
        for (int i = 0; i < kQuestWatched; ++i)
        {
            auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName(g_questWatched[i].name));
            if (c && c->execute)
            {
                g_questWatched[i].original = c->execute;
                c->execute = kQuestWrappers[i];
                LOG_DEBUG("Quests: watching %s (%u parameters) for a friend's scripts", g_questWatched[i].name,
                    c->numParams);
            }
            else
                LOG_WARN("Quests: no %s command; a friend's object scripts' %s stays in their game",
                    g_questWatched[i].name, g_questWatched[i].name);
        }
        static constexpr auto kFactionWrappers = FactionWrappers(std::make_integer_sequence<int, kFactionWatched>{});
        for (int i = 0; i < kFactionWatched; ++i)
        {
            auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName(g_factionWatched[i].name));
            if (c && c->execute)
            {
                g_factionWatched[i].original = c->execute;
                c->execute = kFactionWrappers[i];
            }
            else
                LOG_WARN("Dialogue: no %s command; a friend's line puts our player in factions instead of theirs",
                    g_factionWatched[i].name);
        }
        if (auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName("AddTopic")); c && c->execute)
        {
            g_addTopicOriginal = c->execute;
            c->execute = &AddTopicWatched;
        }
        else
            LOG_WARN("Dialogue: no AddTopic command; topics quests add on the host stay unknown to friends");
        auto* restore = const_cast<CommandInfo*>(g_cmdTable->GetByName("RestoreActorValue"));
        auto* damage = const_cast<CommandInfo*>(g_cmdTable->GetByName("DamageActorValue"));
        if (restore && restore->execute && damage && damage->execute)
        {
            g_restoreValueOriginal = restore->execute;
            restore->execute = &RestoreValueWatched;
            g_damageValueOriginal = damage->execute;
            damage->execute = &DamageValueWatched;
        }
        else
            LOG_WARN("Dialogue: no RestoreActorValue or DamageActorValue; a friend's line heals their stand-in");
        if (!WatchPartyItems())
            LOG_WARN("Party items: no GetItemCount or GetHasNote; a conversation counts only the talker's items");
        static constexpr auto kMenuWrappers = MenuWrappers(std::make_integer_sequence<int, kMenuCommands>{});
        int menus = 0;
        for (int i = 0; i < kMenuCommands; ++i)
        {
            size_t first = std::size(opcodes::kOpensScreen);
            uint16_t opcode = i < static_cast<int>(first) ? opcodes::kOpensScreen[i] : opcodes::kOpensScreenToo[i - first];
            auto* c = opcode == opcodes::kStartConversation ? nullptr :
                const_cast<CommandInfo*>(g_cmdTable->GetByOpcode(opcode));
            if (c && c->execute)
            {
                g_menuCommands[i].name = c->longName;
                g_menuCommands[i].original = c->execute;
                c->execute = kMenuWrappers[i];
                ++menus;
            }
            else if (opcode != opcodes::kStartConversation)
                LOG_DEBUG("Activations: no command %04X", opcode);
        }
        s_done = true;
        LOG_INFO("Activations: watching activators used (%d of %d menu commands)", menus, kMenuCommands);
        return true;
    }

    void KeepActivations(bool on)
    {
        g_keepActivations = on;
        if (!on)
        {
            g_activations.clear();
            g_ownUseRef = nullptr;
            g_ownAnswerOf = nullptr;
            g_ownUseLock.Clear();
            g_sentByReplay.clear();
            g_ownUseTalkers.clear();
            g_ownUseTalkNow = nullptr;
            g_lineUses.clear();
        }
    }

    void BoatNeeds(std::function<bool(uint8_t, coop::Pose&)> poseOf, std::function<uint8_t(uint32_t)> leaderOf)
    {
        g_boatPoseOf = std::move(poseOf);
        g_boatLeaderOf = std::move(leaderOf);
    }

    net::HeadingTo TakeDoorTrip() { return std::exchange(g_doorTripTo, net::HeadingTo{}); }

    uintptr_t CommandCode(const char* name)
    {
        const CommandInfo* info = g_cmdTable && name ? g_cmdTable->GetByName(name) : nullptr;
        return info ? reinterpret_cast<uintptr_t>(info->execute) : 0;
    }

    bool TakeSceneTalk()
    {
        constexpr uint32_t kSceneTalkMs = 5000;
        uint32_t at = std::exchange(g_sceneTalkAt, 0u);
        return at && GetTickCount() - at < kSceneTalkMs;
    }

    TESObjectREFR* TakeOwnUseTalk(uint32_t& topic)
    {
        TESObjectREFR* r = g_ownUseTalkNow;
        topic = std::exchange(g_ownUseTalkTopic, 0u);
        g_ownUseTalkNow = nullptr;
        return r;
    }

    std::vector<FriendsTalk> TakeFriendsTalks() { return std::exchange(g_friendsTalks, {}); }

    bool OpenConversation(TESObjectREFR* npc, uint32_t topic)
    {
        TESForm* form = topic ? LookupForm(topic) : nullptr;
        if (!npc || !form || form->typeID != kFormType_TESTopic)
            return LabActivate(npc);
        // as the game does once an NPC sent to talk about something reaches the player
        using QueueFn = void(__cdecl*)(UInt32, TESObjectREFR*, TESForm*, TESObjectREFR*, UInt32, UInt32);
        reinterpret_cast<QueueFn>(addr::kQueueMenuCreate)(addr::kQueuedDialogMenu, npc, form, nullptr, 1, 0);
        return true;
    }

    void DoLineUses(uint32_t now)
    {
        if (g_lineUses.empty())
            return;
        static Script* s_use = Compile("line's use", "ref rWho\nBegin Function {rWho}\n  Activate rWho 0\nEnd\n");
        static Script* s_moveTo = Compile("line's move", "ref rTo\nBegin Function {rTo}\n  MoveTo rTo\nEnd\n");
        bool menu = InMenu();
        if (menu && !coop::IsDue(now, g_lineUses.front().until))
            return;
        LineUse use = g_lineUses.front();
        g_lineUses.erase(g_lineUses.begin());
        TESObjectREFR* ref = LookupRef(use.command.ref);
        TESObjectREFR* player = Player();
        bool move = use.command.kind == Kind::MoveToRef;
        if (menu || !ref || !player || !(move ? s_moveTo : s_use))
        {
            LOG_WARN("Dialogue: our line's %s %08X not done (%s)", move ? "move to" : "use of", use.command.ref,
                menu ? "we stayed in a menu" : "not here");
            return;
        }
        if (move)
            GoesByBoat(use.command.ref);
        if (move)
            g_scripts->CallFunctionAlt(s_moveTo, player, 1, ref);
        else
            g_scripts->CallFunctionAlt(s_use, ref, 1, player);
        LOG_INFO("Dialogue: our line %s %08X", move ? "moved us to" : "had us use", use.command.ref);
    }

    bool SentByOwnUse(const TESObjectREFR* actor, bool take)
    {
        auto it = actor ? g_ownUseTalkers.find(actor) : g_ownUseTalkers.end();
        if (it == g_ownUseTalkers.end())
            return false;
        bool fresh = !coop::IsDue(GetTickCount(), it->second);
        if (take || !fresh)
            g_ownUseTalkers.erase(it);
        return fresh;
    }

    bool UsedLikeActivator(const TESObjectREFR* ref)
    {
        return (ref && ref->baseForm && ref->baseForm->typeID == kFormType_TESObjectACTI) ||
            ScriptedContainerOrDoor(ref);
    }

    void SendQuestCommandsOf(std::function<bool(uint32_t)> hostRuns)
    {
        g_hostRunsQuest = std::move(hostRuns);
        g_questCommands.clear();
        g_sentQuestCommands.Clear();
    }

    std::vector<net::QuestCommand> TakeQuestCommands()
    {
        return std::move(g_questCommands);
    }

    bool RunQuestCommand(const net::QuestCommand& c, const char** skipped, bool again)
    {
        *skipped = nullptr;
        TESForm* quest = LookupForm(c.quest);
        QuestInfo info;
        if (!quest || quest->typeID != kFormType_TESQuest || !Player() || !ReadQuest(c.quest, info))
        {
            *skipped = "not a quest here";
            return false;
        }
        switch (c.kind)
        {
        case net::QuestCommandKind::SetStage:
            if (!again && std::find(info.done.begin(), info.done.end(), static_cast<uint8_t>(c.number)) !=
                info.done.end())
            {
                *skipped = "that stage is done here";
                return false;
            }
            if (!g_setStageScript)
                g_setStageScript = Compile("set stage",
                    "ref rQuest\n"
                    "int iStage\n"
                    "Begin Function {rQuest, iStage}\n"
                    "  SetStage rQuest iStage\n"
                    "End\n");
            return g_setStageScript && g_scripts->CallFunctionAlt(g_setStageScript, Player(), 2, quest, c.number);
        case net::QuestCommandKind::ShowObjective:
            return ShowObjective(c.quest, c.number, c.on != 0);
        case net::QuestCommandKind::CompleteObjective:
            return CompleteObjective(c.quest, c.number, c.on != 0);
        case net::QuestCommandKind::CompleteQuest:
            if (info.flags & coop::kQuestCompleted)
            {
                *skipped = "completed here";
                return false;
            }
            return CompleteQuest(c.quest);
        }
        return false;
    }

    void FinishFriendsSurgery(const net::QuestCommand& c)
    {
        coop::Surgery what = coop::SurgeryOf(c.script, c.quest, c.kind == net::QuestCommandKind::SetStage,
            c.kind == net::QuestCommandKind::CompleteObjective && c.on, c.number);
        if (what == coop::Surgery::None)
            return;
        static Script* s_repaired = Compile("surgery machine repaired",
            "Begin Function {}\n  set VMS35.bAutoDocRepaired to 1\nEnd\n");
        static Script* s_cured = Compile("Caesar cured",
            "ref rCaesar\nref rMachine\nBegin Function {rCaesar, rMachine}\n"
            "  set VFreeformTheFort.bCaesarInComa to 0\n  set VMS35.nSurgeryStatus to 1\n"
            "  rCaesar.SetRestrained 0\n  rCaesar.IgnoreCrime 0\n  rMachine.SetDestroyed 1\n"
            "  set VStoryEventCaesarCured to 1\nEnd\n");
        // his script asks for the surgery's outcome when he dies, so that comes first
        static Script* s_killed = Compile("Caesar killed by the surgery",
            "ref rCaesar\nref rMachine\nref rLucius\nref rPackage\nint iStatus\n"
            "Begin Function {rCaesar, rMachine, rLucius, rPackage, iStatus}\n"
            "  set VFreeformTheFort.bCaesarInComa to 0\n  set VMS35.nSurgeryStatus to iStatus\n"
            "  rMachine.SetDestroyed 1\n  rCaesar.KillActor rCaesar\n  rLucius.AddScriptPackage rPackage\n"
            "  set VStoryEventCaesarKilled to 2\nEnd\n");
        TESObjectREFR *caesar = LookupRef(coop::kCaesar), *machine = LookupRef(coop::kSurgeryMachine),
            *lucius = LookupRef(coop::kLucius);
        TESForm* confronts = LookupForm(coop::kLuciusConfronts);
        bool done = false;
        if (what == coop::Surgery::Repaired)
            done = s_repaired && g_scripts->CallFunctionAlt(s_repaired, Player(), 0);
        else if (!caesar || !machine)
            done = false;
        else if (what == coop::Surgery::Cured)
            done = s_cured && g_scripts->CallFunctionAlt(s_cured, Player(), 2, caesar, machine);
        else if (lucius && confronts)
            done = s_killed && g_scripts->CallFunctionAlt(s_killed, Player(), 5, caesar, machine, lucius, confronts,
                what == coop::Surgery::KilledByMachine ? 6u : 2u);
        LOG_INFO("Surgery: a friend's: %s%s", what == coop::Surgery::Repaired ? "the machine is repaired" :
            what == coop::Surgery::Cured ? "Caesar is cured" : "Caesar dies", done ? "" : "; NOT done here");
    }

    std::vector<uint32_t> TakeActivations()
    {
        g_ownUseRef = nullptr;
        g_ownAnswerOf = nullptr;
        return std::move(g_activations);
    }

    void UpdateOwnUseLock(uint32_t now, bool inConversation)
    {
        switch (g_ownUseLock.Update(now, PlayerDisabledControls() != 0, inConversation))
        {
        case coop::OwnUseLock::Step::Over:
            LOG_INFO("Activations: our own use's controls lock is over (given back by its own scripts)");
            break;
        case coop::OwnUseLock::Step::GiveBack:
            GiveBackOwnUseControls("nothing gave them back for 60 s");
            break;
        default:
            break;
        }
    }

    bool OwnUseHoldsControls() { return g_ownUseLock.On(); }

    void GiveBackOwnUseControls(const char* why)
    {
        if (!g_ownUseLock.On())
            return;
        uint8_t s = g_ownUseLock.Switches();
        g_ownUseLock.Clear();
        TESObjectREFR* player = Player();
        if (!g_pcEnable || !player)
            return;
        g_scripts->CallFunctionAlt(g_pcEnable, player, 7, s & 1u, (s >> 1) & 1u, (s >> 2) & 1u, (s >> 3) & 1u,
            (s >> 4) & 1u, (s >> 5) & 1u, (s >> 6) & 1u);
        LOG_WARN("Activations: our own use's controls lock given back (%s): switches %02X", why, s);
    }

    FriendsPlaceRun::FriendsPlaceRun(const TESObjectREFR* object) : m_before(g_friendsPlace)
    {
        g_friendsPlace = g_mirroring && InFriendsPlace(object);
    }

    FriendsPlaceRun::~FriendsPlaceRun() { g_friendsPlace = m_before; }

    void HoldPlayerEffects(bool on)
    {
        g_holdPlayerEffects += on ? 1 : -1;
        if (g_holdPlayerEffects < 0)
            g_holdPlayerEffects = 0;
    }

    bool PlayerEffectsHeld() { return g_holdPlayerEffects > 0; }

    void ActivateAsPlayer(TESObjectREFR* ref)
    {
        if (!g_activateAs && ref)
            g_activateAs = Compile("activate as player", "ref rWho\nBegin Function {rWho}\n  Activate rWho 1\nEnd\n");
        if (g_activateAs && ref && Player())
            g_scripts->CallFunctionAlt(g_activateAs, ref, 1, Player());
    }

    bool LabActivate(TESObjectREFR* ref)
    {
        if (!ref || !Player())
            return false;
        using ActivateFn = bool(__thiscall*)(TESObjectREFR*, TESObjectREFR*, UInt32, UInt32, UInt32);
        return reinterpret_cast<ActivateFn>(addr::kRefActivate)(ref, Player(), 0, 0, 1);
    }

    void HoldRewardsFrom(const TESObjectREFR* ref, uint32_t ms)
    {
        if (ref && g_heldRewards.size() < 256)
            g_heldRewards[ref] = GetTickCount() + ms;
    }

    bool WatchPlayerCommands()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        if (!g_cmdTable)
            return false;
        static const std::array<Cmd_Execute, kWatched> kWrappers = Wrappers(std::make_integer_sequence<int, kWatched>());
        int watched = 0;
        for (int i = 0; i < kWatched; ++i)
        {
            auto* info = const_cast<CommandInfo*>(g_cmdTable->GetByName(g_watched[i].name));
            if (!info || !info->execute)
            {
                LOG_WARN("Scripted: no %s command to watch", g_watched[i].name);
                continue;
            }
            g_watched[i].original = info->execute;
            g_watched[i].params = info->numParams;
            if (g_watched[i].kind == Kind::RemoveAllItems || g_watched[i].kind == Kind::RemoveAllTypedItems)
                LOG_INFO("Gear: %s has %u parameters%s", g_watched[i].name, info->numParams,
                    info->numParams <= 8 ? "" : " (more than we read: not followed)");
            if (g_watched[i].popup)
                LOG_INFO("Popups: ShowMessage has %u parameters%s", info->numParams,
                    info->numParams <= 10 ? "" : " (more than we read: the DLCs' boxes aren't skipped)");
            info->execute = kWrappers[i];
            ++watched;
        }
        if (auto* info = const_cast<CommandInfo*>(g_cmdTable->GetByName("ResetHealth")); info && info->execute)
            g_resetHealthOriginal = std::exchange(info->execute, &ResetHealthWatched);
        else
            LOG_WARN("Scripted: no ResetHealth command to watch; a friend's doctor may heal us");
        s_done = true;
        LOG_INFO("Scripted: watching %d script commands (what quest scripts do to our player, for friends)", watched);
        return watched > 0;
    }

    void ScreenFromHost(bool on) { g_screenFromHost = on; }

    void HostRunsNpc(bool (*runs)(const TESObjectREFR* npc)) { g_hostRunsNpc = runs; }

    bool LabKillHere(TESObjectREFR* npc)
    {
        g_labKillHere = true;
        bool ran = RunConsoleLine("kill player", npc);
        g_labKillHere = false;
        return ran;
    }

    void SkipIntroPopups(bool on, const std::vector<std::string>& loadOrder)
    {
        g_skipPopups = on;
        g_popupMessages.clear();
        g_popupScripts.clear();
        if (!on)
            return;
        for (uint32_t id : ids::kPackPopups)
            g_popupMessages.insert(id);
        for (uint32_t id : ids::kPackScripts)
            g_popupScripts.insert(id);
        for (const ids::DlcPopups& dlc : ids::kDlcPopups)
            for (size_t i = 0; i < loadOrder.size() && i < 0xFF; ++i)
                if (_stricmp(loadOrder[i].c_str(), dlc.file) == 0)
                {
                    g_popupMessages.insert(static_cast<uint32_t>(i) << 24 | dlc.broadcast);
                    g_popupMessages.insert(static_cast<uint32_t>(i) << 24 | dlc.loaded);
                }
        LOG_INFO("Popups: the DLCs' intro boxes are skipped (%zu)", g_popupMessages.size());
    }

    bool TakeScriptKill()
    {
        bool killed = g_scriptKill;
        g_scriptKill = false;
        return killed;
    }

    void MirrorPlayerCommands(bool on)
    {
        g_mirroring = on;
        if (!on)
            g_playerCommands.clear();
    }

    void DialogueLineRunning(bool running) { g_inLine += running ? 1 : -1; }

    bool InLineScript() { return g_inLine > 0; }

    TESObjectREFR* LineStandIn() { return g_lineStandIn; }

    void ReplayingOthersLine(bool on, uint8_t player)
    {
        g_replayingLine = on;
        g_linePlayer = on ? player : coop::DoctorPatients::kHost;
    }

    void LineSpeakerStandIn(TESObjectREFR* standIn) { g_lineStandIn = standIn; }

    void SpokeWith(const TESObjectREFR* npc, uint8_t player)
    {
        if (npc)
            g_patients.Said(npc->refID, ScriptOfRef(npc), player);
    }

    void ForgetPatients()
    {
        g_patients.Clear();
        g_friendsTalks.clear();
        g_patientCommands.clear();
    }

    std::vector<PatientCommand> TakePatientCommands() { return std::exchange(g_patientCommands, {}); }

    std::vector<net::PlayerCommand> TakeLineCommands()
    {
        std::vector<net::PlayerCommand> out = std::move(g_lineCommands);
        g_lineCommands.clear();
        return out;
    }

    std::vector<net::PlayerCommand> TakePlayerCommands() { return std::move(g_playerCommands); }

    namespace
    {
        // the place whose guard, door or guard's box <used> is, or -1
        int SearchPlaceAt(const TESObjectREFR* used)
        {
            int place = used ? coop::SearchPlaceOfGuard(used->refID) : -1;
            return place < 0 ? coop::SearchPlaceOfScript(DoorOrBoxScript(used)) : place;
        }
    }

    uint8_t SearchGreets(const TESObjectREFR* guard, uint8_t otherwise)
    {
        int place = guard ? coop::SearchPlaceOfGuard(guard->refID) : -1;
        uint8_t player = otherwise;
        return place >= 0 && g_searches.Stops(place, player, ReadSearchVar) ? player : otherwise;
    }

    void SearchTurn(const TESObjectREFR* used, uint8_t player)
    {
        int place = g_mirroring ? SearchPlaceAt(used) : -1;
        if (place < 0)
            return;
        if (g_searches.Whose(place) != player)
            LOG_INFO("Gear: %s's search is player %u's now, was player %u's", coop::kSearchPlaces[place].where, player,
                g_searches.Whose(place));
        g_searches.Turn(place, player, GetTickCount(), ReadSearchVar, WriteSearchVar,
            coop::SearchPlaceOfGuard(used->refID) < 0);
    }

    void OwnSearchUse(const TESObjectREFR* used)
    {
        if (DoorOrBoxScript(used) == coop::kTimedDoorScript)
            g_timedDoorUser = coop::kSearchHost;
        if (g_mirroring)
            return SearchTurn(used, coop::kSearchHost);
        g_ownSearch.OwnUse(SearchPlaceAt(used));
    }

    void OthersSearchUse(const TESObjectREFR* used, uint8_t player)
    {
        if (DoorOrBoxScript(used) == coop::kTimedDoorScript)
            g_timedDoorUser = player;
        if (g_mirroring)
            return SearchTurn(used, player);
        g_ownSearch.OthersUse(SearchPlaceAt(used), GetTickCount(), ReadSearchVar);
    }

    void OwnSearchTold(uint32_t form, uint32_t var, uint64_t bits) { g_ownSearch.Told(form, var, bits); }

    void ReplayFor(uint8_t player) { g_replayPlayer = player; }

    void SearchJoined(uint8_t player) { g_searches.Joined(player, GetTickCount(), ReadSearchVar, WriteSearchVar); }

    // Their game has just loaded a save: what its lockers hold may not match who was searched here since.
    void SearchVarsAsked(uint8_t player)
    {
        SearchJoined(player);
        for (const net::PlayerCommand& give : SearchGearBack())
            g_searchCommands.push_back({player, give});
    }

    std::vector<net::PlayerCommand> SearchGearBack()
    {
        std::vector<net::PlayerCommand> out;
        for (const coop::SearchPlace& p : coop::kSearchPlaces)
        {
            net::PlayerCommand give;
            give.kind = net::PlayerCommandKind::GiveAllItems;
            give.ref = p.locker;
            give.flags = 1 << net::kCommandArgsShift;
            out.push_back(give);
        }
        return out;
    }

    void SearchesLoaded()
    {
        g_searches.Loaded();
        g_ownSearch.Clear();
        g_timedDoorUser = coop::kSearchHost;
    }

    std::vector<coop::Searches::Saved> SearchesToSave() { return g_searches.ToSave(); }

    bool RestoreSearch(const coop::Searches::Saved& s) { return coop::Searches::Restore(s, WriteSearchVar); }

    void UpdateSearches(uint32_t now, const std::vector<uint8_t>& friends, std::vector<PlayerCommandFor>& commands,
        std::vector<std::pair<uint8_t, net::ScriptVar>>& vars)
    {
        commands = std::move(g_searchCommands);
        g_searchCommands.clear();
        if (!g_mirroring)
        {
            g_searches.AllToHost(now, ReadSearchVar, WriteSearchVar);
            g_ownSearch.Update(now, ReadSearchVar, WriteSearchVar);
            return g_searches.Clear();
        }
        g_searches.Present(friends, now, ReadSearchVar, WriteSearchVar);
        vars = g_searches.Changes(ReadSearchVar);
        g_searches.Update(now, ReadSearchVar, WriteSearchVar);
    }

    int GiveBackAfterReplay()
    {
        std::vector<net::PlayerCommand> gives = std::move(g_replayGiveBacks);
        g_replayGiveBacks.clear();
        int done = 0;
        for (const net::PlayerCommand& c : gives)
            if (ApplyPlayerCommand(c))
            {
                g_gearLockers.GivenBack(c.ref);
                ++done;
            }
        return done;
    }

    bool ApplyPlayerCommand(const net::PlayerCommand& c)
    {
        TESObjectREFR* player = Player();
        if (!g_compiled || !player)
            return false;
        TESForm* form = c.form ? LookupForm(c.form) : nullptr;
        TESObjectREFR* ref = c.ref ? LookupRef(c.ref) : nullptr;
        auto isA = [&](uint8_t type) { return form && form->typeID == type; };
        bool container = ref && ref->baseForm && ref->baseForm->typeID == kFormType_TESObjectCONT;
        auto n = [&](int i) { return static_cast<uint32_t>(c.n[i]); };
        switch (c.kind)
        {
        case Kind::AddItem:
            if (!form || !IsItem(c.form) || c.n[0] < 1)
                return false;
            WhenInventoryFree(player, [id = c.form, a = n(0), b = n(1)](TESObjectREFR* me) {
                if (TESForm* item = LookupForm(id))
                    g_scripts->CallFunctionAlt(g_pcAddItem, me, 3, item, a, b);
            });
            return true;
        case Kind::RemoveItem:
            if (!form || !IsItem(c.form) || c.n[0] < 1)
                return false;
            WhenInventoryFree(player, [id = c.form, a = n(0), b = n(1)](TESObjectREFR* me) {
                if (TESForm* item = LookupForm(id))
                    g_scripts->CallFunctionAlt(g_pcRemoveItem, me, 3, item, a, b);
            });
            return true;
        case Kind::RemoveAllItems:
        case Kind::RemoveAllTypedItems:
        case Kind::GiveAllItems:
        case Kind::GiveAllTypedItems:
        {
            if (!container)
                return false;
            bool typed = c.kind == Kind::RemoveAllTypedItems || c.kind == Kind::GiveAllTypedItems;
            bool take = net::IsTakeKind(c.kind);
            int args = (c.flags & net::kCommandArgsMask) >> net::kCommandArgsShift;
            if (args < 1 || args > kMaxWholeArgs[typed])
                args = kMaxWholeArgs[typed];
            Script* script = take ? g_pcTake[typed][args] : g_pcGive[typed][args];
            if (!script)
                return false;
            TESForm* keep = nullptr;
            if (typed && args >= 5)
            {
                uint32_t list = coop::HoldoutListFor(c.form, Number(g_sneak, player));
                keep = list ? LookupForm(list) : nullptr;
                if (list && (!keep || keep->typeID != kFormType_BGSListForm))
                    return false;
                if (list != c.form)
                    LOG_INFO("Gear: our own Sneak keeps %08X (the host's kept %08X)", list, c.form);
            }
            if (take)
            {
                g_gearLockers.Add(c.ref, false);
                std::vector<Item> held;
                if ((c.flags & net::kCommandOnlyIfEmpty) && (!Contents(ref, held) || !held.empty()))
                {
                    LOG_INFO("Gear: locker %08X already holds %zu kinds of ours: the host's take isn't done again",
                        c.ref, held.size());
                    return true;
                }
            }
            std::vector<Item> inside;
            if (Contents(ref, inside) && !take && inside.empty())
                return true;
            if (take)
                g_scripts->CallFunctionAlt(script, player, static_cast<UInt8>(args), ref, n(0), n(1), n(2), keep);
            else
                g_scripts->CallFunctionAlt(script, ref, static_cast<UInt8>(args - 1), n(0), n(1), n(2), keep);
            size_t was = inside.size();
            Contents(ref, inside);
            LOG_INFO("Gear: %s locker %08X (%s, %d arguments, keeps %08X): it holds %zu kinds of items (%zu before)",
                take ? "our gear into" : "our gear back out of", c.ref, typed ? "typed" : "all", args,
                keep ? keep->refID : 0u, inside.size(), was);
            return true;
        }
        case Kind::EquipItem:
        case Kind::UnequipItem:
            if (!form || !IsItem(c.form))
                return false;
            WhenInventoryFree(player, [equip = c.kind == Kind::EquipItem, id = c.form, a = n(0), b = n(1)](
                TESObjectREFR* me) {
                TESForm* item = LookupForm(id);
                if (item && !(equip && EquipPipBoyItemNow(me, item, a != 0)))
                    g_scripts->CallFunctionAlt(equip ? g_pcEquip : g_pcUnequip, me, 3, item, a, b);
            });
            return true;
        case Kind::AddPerk:
        case Kind::RemovePerk:
            if (!isA(kFormType_BGSPerk))
                return false;
            g_scripts->CallFunctionAlt(c.kind == Kind::AddPerk ? g_pcAddPerk : g_pcRemovePerk, player, 1, form);
            SetOwnImplants();
            return true;
        case Kind::AddNote:
        case Kind::RemoveNote:
            if (!isA(kFormType_BGSNote))
                return false;
            g_scripts->CallFunctionAlt(c.kind == Kind::AddNote ? g_pcAddNote : g_pcRemoveNote, player, 1, form);
            return true;
        case Kind::AddImageSpaceModifier:
        case Kind::RemoveImageSpaceModifier:
            if (!isA(kFormType_TESImageSpaceModifier))
                return false;
            g_scripts->CallFunctionAlt(c.kind == Kind::AddImageSpaceModifier ? g_pcAddImod : g_pcRemoveImod, player, 1, form);
            return true;
        case Kind::DisableControls:
        case Kind::EnableControls:
        {
            uint32_t v[7];
            for (int i = 0; i < 7; ++i)
                v[i] = (c.flags >> i) & 1;
            g_scripts->CallFunctionAlt(c.kind == Kind::DisableControls ? g_pcDisable : g_pcEnable, player, 7, v[0], v[1],
                v[2], v[3], v[4], v[5], v[6]);
            return true;
        }
        case Kind::CastOnSelf:
            if (!isA(kFormType_SpellItem))
                return false;
            g_scripts->CallFunctionAlt(g_pcCast, player, 1, form);
            return true;
        case Kind::AddPlayerPackage:
            if (!isA(kFormType_TESPackage))
                return false;
            g_scripts->CallFunctionAlt(g_pcAddPackage, player, 1, form);
            return true;
        case Kind::RemovePlayerPackage:
            g_scripts->CallFunctionAlt(g_pcRemovePackage, player, 0);
            return true;
        case Kind::CureStage:
        {
            const char* skipped = nullptr;
            if (!coop::IsCureQuest(c.form) || c.n[0] < 0 || c.n[0] > 255)
                return false;
            LOG_INFO("Doctors: our cure (stage %d)", c.n[0]);
            return RunQuestCommand({net::QuestCommandKind::SetStage, c.form, n(0), 0}, &skipped, true);
        }
        case Kind::CureValue:
        {
            const char* value = coop::CurableValue(c.n[0]);
            if (c.n[0] != -1 && (!value || c.n[1] < 1))
                return false;
            LOG_INFO("Doctors: our cure (%s)", value ? value : "all health");
            return RunConsoleLine(value ? ("player.RestoreActorValue " + std::string(value) + " " +
                std::to_string(c.n[1])).c_str() : "player.ResetHealth", nullptr);
        }
        case Kind::AddTopic:
            if (!isA(kFormType_TESTopic) || !g_pcAddTopic)
                return false;
            g_scripts->CallFunctionAlt(g_pcAddTopic, player, 1, form);
            return true;
        case Kind::ShowBox:
        {
            static Script* s_show = Compile("box from an answer", "ref rMessage\nBegin Function {rMessage}\n"
                "  ShowMessage rMessage\nEnd\n");
            if (!isA(kFormType_BGSMessage) || !s_show)
                return false;
            g_scripts->CallFunctionAlt(s_show, player, 1, form);
            return true;
        }
        case Kind::ChangeHealth:
        {
            static Script* s_heal = Compile("line's healing", "float fV\nBegin Function {fV}\n"
                "  if fV > 0\n    RestoreActorValue Health fV\n  else\n    set fV to 0 - fV\n"
                "    DamageActorValue Health fV\n  endif\nEnd\n");
            if (!s_heal || !c.n[0])
                return false;
            g_scripts->CallFunctionAlt(s_heal, player, 1, FloatArg(static_cast<float>(c.n[0])));
            LOG_INFO("Dialogue: our line changed our health by %d", c.n[0]);
            return true;
        }
        case Kind::UseRef:
        case Kind::MoveToRef:
            if (!ref || g_lineUses.size() >= kMaxLineUses)
                return false;
            g_lineUses.push_back({c, GetTickCount() + kLineUseMs});
            return true;
        case Kind::LineSaid:
            if (!TopicInfo(c.form))
                return false;
            HeardSaid(TopicInfo(c.form));
            return true;
        case Kind::SetFactionRank:
            if (!isA(kFormType_TESFaction) || !g_pcFactionRank)
                return false;
            g_scripts->CallFunctionAlt(g_pcFactionRank, player, 2, form, static_cast<uint32_t>(c.n[0] + 1));
            return true;
        }
        return false;
    }

    // Gates that went before MovesItselfByMistake was there: they are in the save where they ended up
    void PutGateDoorsBack(uint32_t now)
    {
        static uint32_t s_next = 0;
        if (!coop::IsDue(now, s_next) || !g_emptyMoveGuard)
            return;
        s_next = now + 1000;
        const TESObjectREFR* me = Player();
        if (!me || !me->parentCell || !me->parentCell->worldSpace || me->parentCell->worldSpace->refID != coop::kGateDoorWorld)
            return;
        for (const coop::GateDoor& door : coop::kGateDoors)
        {
            TESObjectREFR* ref = LookupRef(door.ref);
            if (!ref || (ref->flags & TESForm::kFormFlags_Deleted) || !coop::IsGateMoved(door, ref->posX, ref->posY, ref->posZ))
                continue;
            const float x = ref->posX, y = ref->posY, z = ref->posZ;
            coop::Pose home;
            home.space = coop::kGateDoorWorld;
            home.x = door.x;
            home.y = door.y;
            home.z = door.z;
            home.heading = 0;
            bool done = MoveIntoPlace(ref, home);
            LOG_INFO("Doors: the Strip's gate %08X stood at %.0f, %.0f, %.0f, not in its place: %s", door.ref, x, y, z,
                !done ? "its place isn't loaded" : coop::IsGateMoved(door, ref->posX, ref->posY, ref->posZ) ?
                "couldn't be put back" : "put back");
            if (!done || coop::IsGateMoved(door, ref->posX, ref->posY, ref->posZ))
                s_next = now + 10000;
        }
    }

#ifdef NVCOOP_LAB
    std::string LabFreedUser(const std::string& what)
    {
        if (what == "on" || what == "off")
            g_useFreedUser = what == "off";
        else if (what == "ask" && g_getActionRefOriginal)
        {
            std::vector<TESObjectREFR*> refs;
            ItemsNear(refs, 1000);
            if (refs.empty())
                return "nothing lies here";
            // memory given back to Windows, as in the crash; memory in use again; and a user who is there
            static void* s_givenBack = VirtualAlloc(nullptr, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
            alignas(8) static uint8_t s_reused[sizeof(TESObjectREFR)] = {};
            void* users[] = {s_reused, Player(), static_cast<char*>(s_givenBack) + 0xD20};
            std::string said;
            for (void* user : users)
            {
                reinterpret_cast<void(__thiscall*)(TESObjectREFR*, void*)>(addr::kSetActionRef)(refs[0], user);
                double result = 0;
                GetActionRefWatched(nullptr, nullptr, refs[0], nullptr, nullptr, nullptr, &result, nullptr);
                char id[16];
                snprintf(id, sizeof(id), "%08X ", *reinterpret_cast<UInt32*>(&result));
                said += id;
            }
            reinterpret_cast<void(__thiscall*)(TESObjectREFR*, void*)>(addr::kSetActionRef)(refs[0], nullptr);
            return "users: " + said + "forgotten " + std::to_string(g_freedUsers);
        }
        return "forgotten " + std::to_string(g_freedUsers);
    }

    void LabEmptyMoveGuard(bool on) { g_emptyMoveGuard = on; }
#endif
}
