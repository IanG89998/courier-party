// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/box_answers.h"

#include "coop/box_answers.h"
#include "coop/clock.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/gates.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "game/script_vars.h"
#include "log.h"
#include "nvse/CommandTable.h"
#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"
#include "nvse/GameScript.h"

#include <array>
#include <cstring>
#include <map>
#include <optional>

namespace game
{
    struct BoxRunState
    {
        BoxRunState* before = nullptr;
        const void* locals = nullptr;
        TESObjectREFR* owner = nullptr;
        uint32_t ref = 0, script = 0;
        bool asks = false;                  // a friend's game
        coop::AnswerFacts facts;
        std::optional<net::BoxAnswer> own;  // a friend's: read in this run
        const net::BoxAnswer* theirs = nullptr;   // the host's
        uint8_t player = 0;
        bool read = false, moved = false;
    };

    namespace
    {
        constexpr uint32_t kWaitMs = 3000;      // for our game to run the object's script
        constexpr uint32_t kFarMs = 150;        // it hasn't: only the friend is there, so we do
        constexpr uint32_t kAfterMs = 20000;    // the script goes on by a timer: still the friend's answer
        constexpr uint32_t kQuestMs = 60000;
        constexpr size_t kMostWaiting = 32;

        using Run = BoxRunState;
        struct Waiting { uint8_t player = 0; uint32_t until = 0; net::BoxAnswer answer; };
        struct After { uint8_t player = 0; uint32_t until = 0; bool byUs = false; };

        BoxRole g_role = BoxRole::None;
        Run* g_run = nullptr;            // the innermost script that reads a button. Main thread only
        int g_theirRuns = 0;
        bool g_byUs = false;             // RunAnsweredScripts runs it, not the game
        uint32_t g_buttonOpcode = 0;
        std::map<uint32_t, bool> g_asks;       // by script
        std::vector<net::BoxAnswer> g_answers;
        coop::LateVars g_late;
        std::map<uint32_t, Waiting> g_waiting;                 // by object
        std::vector<std::pair<uint8_t, net::BoxAnswer>> g_unrun;
        std::map<uint32_t, After> g_after;                     // by object
        std::map<uint32_t, After> g_quests;                    // by the quest's script
        coop::AnswerTurns g_turns;

        bool OnMainThread() { return GetCurrentThreadId() == g_mainThread; }

        template <size_t N> bool Listed(const coop::FileForm (&list)[N], uint32_t form)
        {
            static std::vector<std::string> s_order;
            if (s_order.empty())
                s_order = LoadOrder();
            size_t file = form >> 24;
            if (file >= s_order.size())
                return false;
            for (const coop::FileForm& f : list)
                if (f.form == (form & 0xFFFFFF) && _stricmp(f.file, s_order[file].c_str()) == 0)
                    return true;
            return false;
        }

        bool AsksForButton(const Script* script)
        {
            auto [it, isNew] = g_asks.try_emplace(script->refID, false);
            if (isNew)
                it->second = g_buttonOpcode && !Listed(coop::kOwnAnswers, script->refID) &&
                    coop::ReadsButton(static_cast<const uint8_t*>(script->data), script->info.dataLength, g_buttonOpcode);
            return it->second;
        }

        // questions about "player" that a script's answer goes by: the friend's skill and pockets, not the host's
        struct Question
        {
            const char* name;
            bool asks;   // takes an argument: an actor value's number, or a form
            bool form;
            Cmd_Execute original = nullptr;
        };
        Question g_questions[] = {{"GetActorValue", true, false}, {"GetBaseActorValue", true, false},
            {"GetItemCount", true, true}, {"HasPerk", true, true}, {"GetHasNote", true, true}, {"IsInCombat", false, false},
            {"IsSneaking", false, false}};
        static_assert(std::size(g_questions) == net::kPlayerQuestions);

        template <int I>
        bool Asked(COMMAND_ARGS)
        {
            const Question& q = g_questions[I];
            Run* run = g_run;
            if (!run || !thisObj || thisObj != Player() || eventList != run->locals || !OnMainThread() ||
                !(run->asks || run->theirs))
                return q.original(PASS_COMMAND_ARGS);
            UInt32 offset = *opcodeOffsetPtr, value = 0;
            uint32_t arg = 0;
            if (q.asks)
            {
                if (!g_scripts->ExtractArgsEx(paramInfo, scriptData, &offset, scriptObj, eventList, &value))
                    return q.original(PASS_COMMAND_ARGS);
                arg = q.form ? (value ? reinterpret_cast<const TESForm*>(value)->refID : 0) : value;
            }
            bool done = q.original(PASS_COMMAND_ARGS);
            if (run->asks)
                run->facts.Add(I, arg, *result);
            else
                run->facts.Next(I, arg, *result);
            return done;
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> Askers(std::integer_sequence<int, I...>)
        {
            return {&Asked<I>...};
        }

        // What a script does to "player" that the other watchers don't hold back
        struct Held { const char* name; bool anyone; Cmd_Execute original = nullptr; };
        Held g_heldCommands[] = {{"SetActorValue", false}, {"ModActorValue", false}, {"ForceActorValue", false},
            {"DamageActorValue", false}, {"RestoreActorValue", false}, {"ResetHealth", false}, {"AddSpell", false},
            {"RemoveSpell", false}, {"Dispel", false}, {"DispelAllSpells", false}, {"SetLevel", false},
            {"SexChange", false}, {"RewardXP", true}, {"PlaySound", true}, {"SystemSave", true}, {"AutoSave", true},
            {"ShowRecipeMenu", true}, {"ShowSleepWaitMenu", true}, {"ShowBarberMenu", true},
            {"ShowPlasticSurgeonMenu", true}};
        template <int I>
        bool HeldCommand(COMMAND_ARGS)
        {
            const Held& h = g_heldCommands[I];
            if (!InFriendsAnswer() || !OnMainThread() || !(h.anyone || (thisObj && thisObj == Player())))
                return h.original(PASS_COMMAND_ARGS);
            LOG_INFO("Boxes: %s from script %08X not done here (a friend's answer: theirs)", h.name,
                scriptObj ? scriptObj->refID : 0);
            *result = 0;
            return true;
        }
        template <int... I>
        constexpr std::array<Cmd_Execute, sizeof...(I)> Holders(std::integer_sequence<int, I...>)
        {
            return {&HeldCommand<I>...};
        }

        // "begin GameMode" and "begin MenuMode 1001": the script reads the button in one of them, and the box that makes
        // it the second is open in the friend's game, not here. The game passes over a block that isn't to run now by
        // adding the block's length to the line's. (Its table of blocks doesn't do: our entry for MenuMode was never asked)
        // This is behind the call that runs a line, never around it: NVSE's Loop, While and Goto write into the runner's
        // frame at a fixed distance from the line's, and a function of ours in between makes every loop end after one turn.
        uintptr_t g_afterLine = 0;
        void __cdecl AfterBlock(const uint8_t* frame, uint32_t done)   // the frame of ScriptRunner::Run
        {
            if (!(done & 0xFF) || !g_run || !OnMainThread() || !g_run->theirs)
                return;
            auto* script = *reinterpret_cast<Script* const*>(frame + 8);
            if (!script || script->refID != g_run->script)
                return;
            const uint32_t at = *reinterpret_cast<const uint32_t*>(frame - 0x3C);
            auto* length = reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(frame) - 0x14);
            *length = coop::LengthForAnswer(static_cast<const uint8_t*>(script->data), script->info.dataLength, at, *length);
        }
        __declspec(naked) void AfterLine()
        {
            __asm {
                cmp dword ptr [ebp - 0x24], 0x10   // coop::kBeginBlock
                jne on
                push eax
                push eax
                push ebp
                call AfterBlock
                add esp, 8
                pop eax
            on:
                jmp dword ptr [g_afterLine]
            }
        }
        static_assert(coop::kBeginBlock == 0x10);

        void DropOld(std::map<uint32_t, After>& from, uint32_t now)
        {
            std::erase_if(from, [&](const auto& a) { return coop::IsDue(now, a.second.until); });
        }
    }

    bool HookBoxAnswers()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        if (!g_cmdTable || !g_scripts)
            return false;
        s_done = true;
        const CommandInfo* button = g_cmdTable->GetByName("GetButtonPressed");
        g_buttonOpcode = button ? button->opcode : 0;
        static constexpr auto kAskers = Askers(std::make_integer_sequence<int, static_cast<int>(std::size(g_questions))>());
        static constexpr auto kHolders = Holders(std::make_integer_sequence<int, static_cast<int>(std::size(g_heldCommands))>());
        int missing = 0;
        auto watch = [&](const char* name, Cmd_Execute& original, Cmd_Execute by) {
            auto* c = const_cast<CommandInfo*>(g_cmdTable->GetByName(name));
            if (!c || !c->execute)
            {
                ++missing;
                LOG_WARN("Boxes: no %s command", name);
                return;
            }
            original = c->execute;
            c->execute = by;
        };
        for (size_t i = 0; i < std::size(g_questions); ++i)
            watch(g_questions[i].name, g_questions[i].original, kAskers[i]);
        for (size_t i = 0; i < std::size(g_heldCommands); ++i)
            watch(g_heldCommands[i].name, g_heldCommands[i].original, kHolders[i]);
        static constexpr uint8_t kAfterLine[] = {0x0F, 0xB6, 0xC0, 0x85, 0xC0};   // movzx eax, al; test eax, eax
        if (!HookStart(addr::kRunnerAfterLine, kAfterLine, sizeof(kAfterLine), reinterpret_cast<const void*>(&AfterLine),
            g_afterLine))
        {
            LOG_WARN("Boxes: the game's script runner isn't as expected; friends' answers stay in their game");
            g_buttonOpcode = 0;
        }
        LOG_INFO("Boxes: a friend's answer runs in the host's game (%d commands missing)", missing);
        return true;
    }

    void SetBoxRole(BoxRole role)
    {
        if (role == g_role)
            return;
        g_role = role;
        g_answers.clear();
        g_late.Clear();
        g_waiting.clear();
        g_unrun.clear();
        g_after.clear();
        g_quests.clear();
        g_turns.Clear();
    }

    BoxRun::BoxRun(const Script* script, TESObjectREFR* owner, const TESObjectREFR* container, const void* locals)
    {
        if (g_role == BoxRole::None || (g_role == BoxRole::Host && g_waiting.empty() && g_after.empty()) ||
            !OnMainThread() || !script || !owner || container || owner == Player() || !script->data ||
            script->info.type != Script::eType_Object || !(script->flags & TESForm::kFormFlags_Initialized) ||
            !script->refID || net::IsMadeWhilePlaying(script->refID) || net::IsMadeWhilePlaying(owner->refID) ||
            !AsksForButton(script))
            return;
        auto* run = m_run = new Run;
        run->before = g_run;
        g_run = run;
        run->locals = locals;
        run->owner = owner;
        run->ref = owner->refID;
        run->script = script->refID;
        if (g_role == BoxRole::Friend)
        {
            run->asks = !IsGateRef(run->ref);
            return;
        }
        uint32_t now = GetTickCount();
        auto waits = g_waiting.find(run->ref);
        if (waits != g_waiting.end() && waits->second.answer.script == run->script)
        {
            run->theirs = &waits->second.answer;
            run->player = waits->second.player;
            run->facts = coop::AnswerFacts(run->theirs->facts);
            for (const net::ScriptVar& v : run->theirs->own)
                WriteScriptVar(owner, v.var, v.bits);
        }
        else if (auto after = g_after.find(run->ref); after != g_after.end())
        {
            if (coop::IsDue(now, after->second.until))
                g_after.erase(after);
            else
            {
                run->player = after->second.player;
                after->second.byUs = after->second.byUs && g_byUs;   // our player is there now: the game runs it
            }
        }
        if (!run->player)
            return;
        ++g_theirRuns;
        ReplayFor(run->player);
        HoldPlayerEffects(true);
    }

    BoxRun::~BoxRun()
    {
        Run* run = m_run;
        if (!run)
            return;
        g_run = run->before;
        if (run->player)
        {
            --g_theirRuns;
            HoldPlayerEffects(false);
        }
        uint32_t now = GetTickCount();
        if (run->theirs)
        {
            auto waits = g_waiting.find(run->ref);
            if (run->read)
            {
                g_after[run->ref] = {run->player, now + kAfterMs, g_byUs};
                LOG_INFO("Boxes: player %u's button %u on %08X (script %08X) done here", run->player,
                    run->theirs->button, run->ref, run->script);
            }
            else if (waits != g_waiting.end())
            {
                LOG_WARN("Boxes: %08X's script %08X didn't ask for player %u's button here", run->ref, run->script,
                    run->player);
                g_unrun.push_back({run->player, waits->second.answer});
            }
            g_waiting.erase(run->ref);
        }
        if (run->own && g_answers.size() < kMostWaiting)
        {
            run->own->facts = run->facts.All();
            g_late.Answered(run->ref, now);
            g_answers.push_back(std::move(*run->own));
        }
        delete run;
    }

    bool AnswerButton(const void* locals, double* result)
    {
        if (!g_run || g_run->locals != locals || !OnMainThread())
            return false;
        if (!g_run->theirs && g_byUs)
        {
            *result = -1;   // a button our player presses now is for another box
            return true;
        }
        if (!g_run->theirs)
            return false;
        *result = g_run->read ? -1 : g_run->theirs->button;
        g_run->read = true;
        return true;
    }

    void ButtonRead(TESObjectREFR* on, const void* locals, int button)
    {
        if (!OnMainThread() || button < 0)
            return;
        if (g_role == BoxRole::Host && on)
        {
            g_turns.Take(on->refID, 0, GetTickCount());
            g_after.erase(on->refID);
        }
        Run* run = g_run;
        if (!run || !run->asks || run->own || run->locals != locals || button > net::kMaxBoxButton)
            return;
        net::BoxAnswer a;
        a.ref = run->ref;
        a.script = run->script;
        a.button = static_cast<uint8_t>(button);
        ReadScriptVars(run->owner, a.own);
        if (a.own.size() > net::kMaxAnswerVars)
        {
            LOG_WARN("Boxes: %08X's script has %zu variables: too many to send", run->ref, a.own.size());
            return;
        }
        run->own = std::move(a);
    }

    bool InOwnAnswer()
    {
        if (!OnMainThread())
            return false;
        for (Run* run = g_run; run; run = run->before)
            if (run->own)
                return true;
        return false;
    }

    void AddAnswersCommand(const net::QuestCommand& c)
    {
        for (Run* run = g_run; run; run = run->before)
            if (run->own)
            {
                if (run->own->commands.size() < net::kMaxAnswerCommands)
                    run->own->commands.push_back(c);
                return;
            }
    }

    std::vector<net::BoxAnswer> TakeBoxAnswers() { return std::exchange(g_answers, {}); }
    bool KeepVarForLater(const net::ScriptVar& v) { return g_late.Keep(v, GetTickCount()); }
    std::vector<net::ScriptVar> LateScriptVars() { return g_late.Due(GetTickCount()); }

    bool InFriendsAnswer() { return g_theirRuns > 0; }

    OutOfFriendsAnswer::OutOfFriendsAnswer() : m_runs(InFriendsAnswer() && OnMainThread() ? g_theirRuns : 0), m_held(0)
    {
        if (!m_runs)
            return;
        g_theirRuns = 0;
        for (; PlayerEffectsHeld(); ++m_held)
            HoldPlayerEffects(false);
    }
    OutOfFriendsAnswer::~OutOfFriendsAnswer()
    {
        if (!m_runs)
            return;
        g_theirRuns = m_runs;
        for (; m_held; --m_held)
            HoldPlayerEffects(true);
    }

    bool FollowsMovedFriend(TESObjectREFR* who)
    {
        if (!g_run || !g_run->theirs || !who)
            return false;
        if (who == Player())
        {
            g_run->moved = true;
            return false;
        }
        return g_run->moved && IsTeammate(who);
    }

    void AnswerStartsQuest(const TESForm* quest)
    {
        if (!g_run || !g_run->player || !quest || quest->typeID != kFormType_TESQuest ||
            !Listed(coop::kAnswerQuests, quest->refID))
            return;
        const Script* script = static_cast<const TESQuest*>(quest)->scriptable.script;
        if (!script)
            return;
        g_quests[script->refID] = {g_run->player, GetTickCount() + kQuestMs};
        LOG_INFO("Boxes: quest %08X acts on player %u, whose answer started it", quest->refID, g_run->player);
    }

    uint8_t AnswerQuestPlayer(const Script* script)
    {
        if (g_quests.empty() || !script)
            return 0;
        auto it = g_quests.find(script->refID);
        return it == g_quests.end() || coop::IsDue(GetTickCount(), it->second.until) ? 0 : it->second.player;
    }

    const char* RefuseBoxAnswer(TESObjectREFR* ref, const net::BoxAnswer& answer)
    {
        TESForm* script = LookupForm(answer.script);
        if (!ref || ScriptOfRef(ref) != answer.script || !script || script->typeID != kFormType_Script)
            return "that object doesn't carry that script here";
        if (IsGateRef(answer.ref) || !AsksForButton(static_cast<const Script*>(script)))
            return "that script's answers aren't taken from a friend";
        return nullptr;
    }

    bool GiveBoxAnswer(uint8_t player, const net::BoxAnswer& answer)
    {
        uint32_t now = GetTickCount();
        if (!g_turns.Take(answer.ref, player, now) || (g_waiting.size() >= kMostWaiting && !g_waiting.count(answer.ref)))
            return false;
        auto it = g_waiting.find(answer.ref);
        if (it != g_waiting.end())   // one after another within a frame: the earlier one's quest commands still count
            g_unrun.push_back({it->second.player, it->second.answer});
        g_waiting[answer.ref] = {player, now + kWaitMs, answer};
        return true;
    }

    // The game runs an object's script only near its own player. Where only the friend is, we run it: with their answer,
    // and then for as long as a timer may go on
    void RunAnsweredScripts()
    {
        if (g_role != BoxRole::Host || (g_waiting.empty() && g_after.empty()) || !OnMainThread() || g_run)
            return;
        uint32_t now = GetTickCount();
        std::vector<uint32_t> refs;
        for (const auto& [ref, w] : g_waiting)
            if (now - (w.until - kWaitMs) >= kFarMs)
                refs.push_back(ref);
        for (const auto& [ref, a] : g_after)
            if (a.byUs && !g_waiting.count(ref) && !coop::IsDue(now, a.until))
                refs.push_back(ref);
        for (uint32_t id : refs)
        {
            TESObjectREFR* ref = LookupRef(id);
            if (!ref || !IsEnabled(ref) || (ref->flags & TESForm::kFormFlags_Deleted))
                continue;
            g_byUs = true;
            reinterpret_cast<bool(__thiscall*)(TESObjectREFR*)>(addr::kRunRefScript)(ref);
            g_byUs = false;
        }
    }

    std::vector<std::pair<uint8_t, net::BoxAnswer>> TakeUnrunAnswers()
    {
        uint32_t now = GetTickCount();
        for (auto it = g_waiting.begin(); it != g_waiting.end();)
        {
            if (!coop::IsDue(now, it->second.until))
            {
                ++it;
                continue;
            }
            LOG_WARN("Boxes: %08X's script %08X didn't run here within %u s of player %u's answer", it->first,
                it->second.answer.script, kWaitMs / 1000, it->second.player);
            g_unrun.push_back({it->second.player, it->second.answer});
            it = g_waiting.erase(it);
        }
        DropOld(g_after, now);
        DropOld(g_quests, now);
        return std::exchange(g_unrun, {});
    }
}
