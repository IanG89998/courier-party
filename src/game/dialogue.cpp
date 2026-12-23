// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/dialogue.h"

#include "coop/clock.h"
#include "coop/doctors.h"
#include "coop/searches.h"
#include "game/addresses.h"
#include "game/companions.h"
#include "game/game.h"
#include "game/gates.h"
#include "game/internal.h"
#include "game/npcs.h"
#include "game/party_items.h"
#include "game/progress.h"
#include "game/quests.h"
#include "game/script_vars.h"
#include "game/standins.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace game
{
    namespace
    {
        constexpr uint32_t kOurConversationMs = 2000;
        constexpr uint32_t kHeldGreetMs = 20000;
        constexpr const char* kNotHereYet = "Not here yet: the host's game hasn't loaded them";
        constexpr uint32_t kSettleConversationMs = 500;

        Dialogue* g_dialogue = nullptr;
        uint8_t* g_original = nullptr;

        void RunOriginal(void* info, uint32_t onEnd, TESObjectREFR* speaker)
        {
            using Fn = void(__thiscall*)(void*, uint32_t, TESObjectREFR*);
            DialogueLineRunning(true);
            reinterpret_cast<Fn>(g_original)(info, onEnd, speaker);
            DialogueLineRunning(false);
        }

        void __fastcall RunResultScriptHook(void* info, void*, uint32_t onEnd, TESObjectREFR* speaker)
        {
            if (g_dialogue)
                g_dialogue->Line(info, onEnd, speaker);
            else
                RunOriginal(info, onEnd, speaker);
        }

        using DoIdle = void(__thiscall*)(void*);
        DoIdle g_doIdle = nullptr;

        void __fastcall DoIdleHook(void* menu)
        {
            if (!g_dialogue || !g_dialogue->HoldOptions(menu))
                return g_doIdle(menu);
            // its turn as if it were showing options: the camera and all else go on, but it doesn't go to the next ones
            auto& state = *reinterpret_cast<uint32_t*>(static_cast<char*>(menu) + layout::kDialogMenuState);
            state = layout::kDialogIdle;
            g_doIdle(menu);
            if (state == layout::kDialogIdle)
                state = layout::kDialogLoadSpeech;
        }

        // once, with a conversation open: the screen's vtable is found from the screen itself
        void HookConversationScreen()
        {
            static bool s_tried = false;
            void* menu = *reinterpret_cast<void* const*>(addr::kDialogMenu);
            if (s_tried || !menu)
                return;
            s_tried = true;
            constexpr int kSlots = 24;
            auto* slots = *static_cast<uintptr_t**>(menu);
            auto* slot = std::find(slots, slots + kSlots, addr::kDialogMenuDoIdle);
            DWORD old;
            if (slot == slots + kSlots || !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
                return LOG_WARN("Dialogue: the conversation screen isn't as expected (another plugin changed it?); its "
                    "options won't wait for the host's answer");
            g_doIdle = reinterpret_cast<DoIdle>(*slot);
            *slot = reinterpret_cast<uintptr_t>(&DoIdleHook);
            VirtualProtect(slot, sizeof(*slot), old, &old);
            LOG_INFO("Dialogue: our conversations' options wait for the host's answer");
        }

        void JumpTo(uint8_t* from, const void* to)
        {
            from[0] = 0xE9;
            int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - reinterpret_cast<uintptr_t>(from + 5));
            std::memcpy(from + 1, &rel, 4);
        }

        bool InstallHook()
        {
            static const uint8_t kStart[6] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C};
            auto* at = reinterpret_cast<uint8_t*>(addr::kTopicInfoRunResultScript);
            auto* back = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE,
                PAGE_EXECUTE_READWRITE));
            if (!back)
                return false;
            size_t length = 6;
            if (std::memcmp(at, kStart, 6) == 0)
            {
                std::memcpy(back, at, 6);
                JumpTo(back + 6, at + 6);
            }
            else if (at[0] == 0xE9)
            {
                int32_t rel;
                std::memcpy(&rel, at + 1, 4);
                JumpTo(back, at + 5 + rel);
                length = 5;
                LOG_INFO("Dialogue: another plugin hooks the game's dialogue scripts too; ours goes first and passes on");
            }
            else
            {
                VirtualFree(back, 0, MEM_RELEASE);
                LOG_ERROR("Dialogue: the game's dialogue script function isn't as expected (%02X %02X %02X); "
                    "conversations won't be shared", at[0], at[1], at[2]);
                return false;
            }
            DWORD old;
            if (!VirtualProtect(at, length, PAGE_EXECUTE_READWRITE, &old))
            {
                VirtualFree(back, 0, MEM_RELEASE);
                return false;
            }
            g_original = back;
            JumpTo(at, reinterpret_cast<const void*>(&RunResultScriptHook));
            if (length == 6)
                at[5] = 0x90;
            VirtualProtect(at, length, old, &old);
            FlushInstructionCache(GetCurrentProcess(), at, length);
            return true;
        }
    }

    void Dialogue::Install(coop::Coop& coop, const Npcs& npcs, Progress& progress, const StandIns& standIns,
        Quests& quests)
    {
        if (g_original)
            return;
        m_coop = &coop;
        m_npcs = &npcs;
        m_progress = &progress;
        m_standIns = &standIns;
        m_quests = &quests;
        m_thread = GetCurrentThreadId();
        if (InstallHook())
        {
            g_dialogue = this;
            LOG_INFO("Dialogue: hooked dialogue lines' scripts");
        }
        if (InstallSayHooks())
            LOG_INFO("Dialogue: other players' conversations can be heard (hooked the game's line picking)");
        else
            LOG_ERROR("Dialogue: the game's line picking isn't as expected; other players' conversations are "
                "subtitles only");
    }

    uint32_t Dialogue::HostRef(TESObjectREFR* ref) const
    {
        if (!ref)
            return 0;
        return m_coop->GetRole() == coop::Role::Host ? RefId(ref) : m_npcs->HostRefOf(RefId(ref));
    }

    void Dialogue::Line(void* info, uint32_t onEnd, TESObjectREFR* speaker)
    {
        if (speaker && speaker != DialoguePartner() && SaidForOthers(speaker, info))
            return;
        // the last line they said to another player ends only now that they talk to us
        if (speaker && onEnd && info != m_lineStarted && SaidForOthers(speaker, info))
        {
            LOG_DEBUG("Dialogue: line %08X, which %s said to another player, ends in our conversation: not ours",
                TopicInfoId(info), Name(speaker));
            return;
        }
        if (onEnd && m_endedEarly && info == m_endedEarly && GetCurrentThreadId() == m_thread)
        {
            m_endedEarly = nullptr;   // HoldOptions did this already
            return;
        }
        if (m_replaying || GetCurrentThreadId() != m_thread || !m_coop || !m_coop->InGame() || !speaker)
            return RunOriginal(info, onEnd, speaker);
        TESObjectREFR* partner = DialoguePartner();
        LOG_DEBUG("Dialogue: line %08X (%s) %s, said by %s %08X; conversation screen %s %08X", TopicInfoId(info),
            TopicInfoPrompt(info).c_str(), onEnd ? "ends" : "starts", Name(speaker), RefId(speaker),
            partner ? "with" : "closed", partner ? RefId(partner) : 0);
        bool host = m_coop->GetRole() == coop::Role::Host;
        if (speaker != partner)
            return RunOriginal(info, onEnd, speaker);
        if (!onEnd)
            m_lineStarted = info;
        if (!host && m_npcs->IsHeld(RefId(speaker)))
        {
            ++m_linesSkipped;
            LOG_INFO("Dialogue: line %08X's script not run here (%s is held: not in the host's game here yet)",
                TopicInfoId(info), Name(speaker));
            return;
        }
        uint32_t now = GetTickCount();
        if (!host && !m_openSince && now - m_lastActivate > kOurConversationMs && OwnUseHoldsControls())
        {
            m_lastActivate = now;
            LOG_INFO("Dialogue: %s started a conversation while our own use holds our controls: ours", Name(speaker));
        }
        if (host && !m_openSince && !m_greetDecided && now - m_lastActivate > kOurConversationMs &&
            !OwnUseHoldsControls() && !SentByOwnUse(speaker, false))
            DecideGreeting(speaker, now);
        bool ours = host ? !(m_greetDecided && m_greetTo != m_coop->MyPlayerId()) :
            m_openSince ? m_ours : now - m_lastActivate <= kOurConversationMs || SentByOwnUse(speaker, false) ||
            HostSentGreeting(speaker, now);
        if (!ours || !m_coop->MayTalk())
        {
            ++m_linesSkipped;
            LOG_INFO("Dialogue: line %08X's script not run here (%s)", TopicInfoId(info),
                ours ? "someone else is talking" : host ? "another player's greeting" :
                "an NPC started this conversation here");
            return;
        }
        if (host)
            return RunHostsOwn(info, onEnd, speaker);
        RunOwn(info, onEnd, speaker);
    }

    // The host's game runs a line's script: the script variables it sets, which decide what may be said next, go to
    // the friends (a quest's with the next look at the quests, a character's from here).
    void Dialogue::RunAndShare(void* info, bool onEnd, TESObjectREFR* speaker, const std::function<void()>& run)
    {
        if (!HasResultScript(info, onEnd))
            return run();
        std::vector<net::ScriptVar> before, after, changed;
        std::vector<uint32_t> refs;
        for (TESObjectREFR* ref : RefsOfLine(info, onEnd, speaker))
        {
            refs.push_back(RefId(ref));
            ReadScriptVars(ref, before);
        }
        run();
        for (uint32_t ref : refs)
            ReadScriptVars(LookupRef(ref), after);
        for (const net::ScriptVar& v : after)
            if (std::find(before.begin(), before.end(), v) == before.end())
                changed.push_back(v);
        m_quests->ShareVars(*m_coop, changed);
        LookAtQuestsNow();
    }

    void Dialogue::ShareSaid(void* info)
    {
        if (!MattersToOthers(info))
            return;
        net::PlayerCommand c;
        c.kind = net::PlayerCommandKind::LineSaid;
        c.form = TopicInfoId(info);
        if (!net::IsMadeWhilePlaying(c.form))
            m_coop->SharePlayerCommand(c);
    }

    void Dialogue::RunHostsOwn(void* info, uint32_t onEnd, TESObjectREFR* speaker)
    {
        TalkedAtGate(speaker);
        SpokeWith(speaker, coop::DoctorPatients::kHost);
        if (!onEnd)
            ShareSaid(info);
        SearchTurn(speaker, coop::kHostPlayerId);
        RunAndShare(info, onEnd != 0, speaker, [&] { RunOriginal(info, onEnd, speaker); });
        if (onEnd)
            BodyguardLineRan(TopicInfoId(info), coop::kHostPlayerId);
        TakeFromParty();
    }

    // what a line's script took that another player has
    void Dialogue::TakeFromParty()
    {
        for (const PartyTake& t : TakePartyTakes())
            if (t.player == m_coop->MyPlayerId())
                ApplyPlayerCommand(t.command);
            else
                m_coop->SharePlayerCommandWith(t.player, t.command);
    }

    bool Dialogue::HoldOptions(const void* menu)
    {
        if (!m_coop || !m_coop->InGame() || m_coop->GetRole() == coop::Role::Host || !m_openSince || !m_ours ||
            m_closed || GetCurrentThreadId() != m_thread ||
            At<uint32_t>(menu, layout::kDialogMenuState) != layout::kDialogLoadSpeech ||
            At<uint8_t>(menu, layout::kDialogMenuService) ||
            At<uint32_t>(menu, layout::kDialogMenuGoodbye) == layout::kDialogForceGoodbye)
            return false;
        TESObjectREFR* speaker = DialoguePartner();
        void* info = *reinterpret_cast<void* const*>(addr::kDialogMenuInfo);
        if (info != m_lineStarted)
            return false;   // at first the screen can still name the last conversation's line, whose end was run then
        if (!speaker || !At<uint8_t>(speaker, layout::kSpeakingDone) || !info ||
            (At<uint8_t>(info, layout::kTopicInfoFlags) & layout::kTopicInfoGoodbye) || MoreToSay())
            return false;
        // The line is over: the screen would run its end script and look up the next options in one go. The end
        // goes to the host first, and the screen's own call of it is skipped (Line).
        if (m_endedEarly != info)
        {
            Line(info, 1, speaker);
            m_endedEarly = info;
            if (At<uint8_t>(menu, layout::kDialogMenuService))
                return false;   // it opened a trade, repair or healing screen: the game's own steps for that
        }
        bool late = false;
        bool wait = m_wait.Waiting(GetTickCount(), late);
        if (late)
            LOG_WARN("Dialogue: no answer from the host to our line %08X within %u ms; going on", TopicInfoId(info),
                coop::LineAnswers::kMostMs);
        return wait;
    }

    void Dialogue::RunOwn(void* info, uint32_t onEnd, TESObjectREFR* speaker)
    {
        TalkedAtGate(speaker);
        uint32_t hostSpeaker = HostRef(speaker);
        if (!hostSpeaker)
        {
            // only in our game: nothing in the host's game to decide it
            LOG_WARN("Dialogue: %s isn't in the host's game; line %08X run here alone, not sent", Name(speaker),
                TopicInfoId(info));
            return RunOriginal(info, onEnd, speaker);
        }
        // The host's game runs the line's result script, as ours: what it does to the world, to quests, to NPCs and
        // to our player comes back from there. Ours runs only what shows something here: a screen it opens, a topic
        // it adds, a message.
        int kept = 0, dropped = 0;
        std::vector<uint8_t> part;
        const char* here = "nothing";
        net::DialogueLine line{TopicInfoId(info), onEnd != 0, hostSpeaker, 0, HeldForLine(info, onEnd != 0),
            m_wait.Heard(), HasResultScript(info, onEnd != 0) ? OurTalkerStats() : net::TalkerStats{}};
        if (!HasResultScript(info, onEnd != 0))
            RunOriginal(info, onEnd, speaker);   // marks it said
        else
            switch (FriendPartOf(info, onEnd != 0, part, kept, dropped))
            {
            case FriendPart::Nothing:
                RunWithoutScript(info, onEnd != 0, [&] { RunOriginal(info, onEnd, speaker); });
                break;
            case FriendPart::Some:
                RunWithScriptData(info, onEnd != 0, part, [&] { RunOriginal(info, onEnd, speaker); });
                here = "its screen, topic or message part";
                break;
            case FriendPart::Unreadable:
            {
                // can't tell its statements apart: run it here too, as before (seen in no line so far)
                int32_t xp = PlayerXp(), karma = PlayerKarma();
                RunOriginal(info, onEnd, speaker);
                if (PlayerXp() != xp || PlayerKarma() != karma)
                    m_progress->Expect(PlayerXp() - xp, PlayerKarma() - karma);
                here = "all of it (its script couldn't be read)";
                LOG_WARN("Dialogue: line %08X's %s script couldn't be read statement by statement; run here too",
                    TopicInfoId(info), onEnd ? "end" : "start");
                break;
            }
            }
        if (!m_reportedTalking || m_reportedNpc != hostSpeaker)
        {
            m_coop->SetMyConversation(true, hostSpeaker);
            m_reportedTalking = true;
            m_reportedNpc = hostSpeaker;
        }
        if (HasResultScript(info, onEnd != 0))
            line.seq = m_wait.Sent(GetTickCount());
        m_coop->SendDialogueLine(line);
        if (onEnd)
            SaidAtGate(line.info);
        ++m_linesSent;
        LOG_INFO("Dialogue: our line %08X (\"%s\", %s) said to %s: sent to the host's game, which runs it; run here: "
            "%s (%d statements kept, %d left to the host)", TopicInfoId(info), TopicInfoPrompt(info).c_str(),
            onEnd ? "end" : "start", Name(speaker), here, kept, dropped);
    }

    void Dialogue::RunForFriend(uint8_t player, const net::DialogueLine& line)
    {
        m_lastFriendLine = player;
        m_lastFriendLineAt = GetTickCount();
        void* info = TopicInfo(line.info);
        TESObjectREFR* speaker = LookupRef(line.speaker);
        if (!info || !speaker || !IsActor(speaker))
            return LOG_WARN("Dialogue: %s's line %08X said by %08X: %s", m_coop->NameOf(player).c_str(), line.info,
                line.speaker, !info ? "not a dialogue line" : "no such character here");
        if (!line.onEnd && MattersToOthers(info))
        {
            HeardSaid(info);
            ShareSaid(info);
        }
        if (!HasResultScript(info, line.onEnd))
            return;
        uint64_t key = (static_cast<uint64_t>(line.info) << 1) | (line.onEnd ? 1 : 0);
        uint32_t now = GetTickCount();
        auto last = m_friendLinesRun.find(player);
        if (last != m_friendLinesRun.end() && last->second.first == key && now - last->second.second < 500)
            return LOG_INFO("Dialogue: %s's line %08X came twice within 0.5 s; run once",
                m_coop->NameOf(player).c_str(), line.info);
        m_friendLinesRun[player] = {key, now};
        // In the line, "player" is the friend who said it: its stand-in here. What it does to that player (items,
        // perks, notes, factions) is sent to the friend's game; the screen it opens is theirs, not shown here.
        TESObjectREFR* standIn = m_standIns ? m_standIns->Character(player) : nullptr;
        if (standIn && IsDead(standIn))
            standIn = nullptr;
        int swapped = standIn ? SwapRefsInResultScript(info, line.onEnd, Player(), standIn) : 0;
        uint16_t screen = ScreenCommandIn(info, line.onEnd);
        std::vector<Item> before, after;
        bool counted = Contents(Player(), before);
        std::vector<Item> heldBefore, heldAfter;
        bool heldCounted = standIn && Contents(standIn, heldBefore);
        int32_t xp = PlayerXp(), karma = PlayerKarma();
        m_replaying = true;
        SearchTurn(speaker, player);
        ReplayFor(player);
        ReplayingOthersLine(true, player);
        LineSpeakerStandIn(standIn);
        SpokeWith(speaker, player);
        m_takings.Said(player, line.seq, line.heard);
        std::vector<net::HeldItem> held = line.held;
        for (net::HeldItem& h : held)
        {
            int32_t left = m_takings.Left(player, h.form, h.count);
            if (left != h.count)
                LOG_INFO("Dialogue: %s counted %d of %08X; %d after what their last line took",
                    m_coop->NameOf(player).c_str(), h.count, h.form, left);
            h.count = left;
        }
        LineSpeakerHolds(player, held, line.stats);
        RunAndShare(info, line.onEnd, speaker, [&] { RunOriginal(info, line.onEnd ? 1 : 0, speaker); });
        if (line.onEnd)
            BodyguardLineRan(line.info, player);
        LineSpeakerDone();
        LineSpeakerStandIn(nullptr);
        ReplayingOthersLine(false);
        m_replaying = false;
        if (swapped)
            SwapRefsInResultScript(info, line.onEnd, standIn, Player());
        ++m_linesRun;
        std::vector<net::PlayerCommand> theirs = TakeLineCommands();
        // what it emptied into them (a locker, a companion's own armour) went to the stand-in: theirs too
        if (heldCounted && Contents(standIn, heldAfter))
        {
            std::map<uint32_t, int32_t> got;
            for (const Item& i : heldAfter)
                got[i.id] += i.count;
            for (const Item& i : heldBefore)
                got[i.id] -= i.count;
            for (auto& [id, delta] : got)
                if (delta > 0 && delta <= net::kMaxPlayerCommandNumber && !net::IsMadeWhilePlaying(id))
                {
                    ChangeItem(standIn, id, -delta);
                    net::PlayerCommand c;
                    c.kind = net::PlayerCommandKind::AddItem;
                    c.form = id;
                    c.n[0] = delta;
                    theirs.push_back(c);
                    LOG_INFO("Dialogue: %s's line gave their stand-in %08X x%d: given to them in their game",
                        m_coop->NameOf(player).c_str(), id, delta);
                }
        }
        for (const net::PlayerCommand& c : theirs)
        {
            m_coop->SharePlayerCommandWith(player, c);
            if (c.kind == net::PlayerCommandKind::RemoveItem)
                m_takings.Took(player, line.seq, c.form, c.n[0]);
        }
        int putBack = 0;
        if (counted && Contents(Player(), after))
        {
            std::map<uint32_t, int32_t> change;
            for (const Item& i : after)
                change[i.id] += i.count;
            for (const Item& i : before)
                change[i.id] -= i.count;
            for (auto& [id, delta] : change)
                if (delta)
                {
                    ChangeItem(Player(), id, -delta);
                    ++putBack;
                    LOG_INFO("Dialogue: %s's line changed our player's %08X by %d; put back",
                        m_coop->NameOf(player).c_str(), id, delta);
                }
        }
        else
            LOG_WARN("Dialogue: couldn't count our inventory around %s's line", m_coop->NameOf(player).c_str());
        TakeFromParty();
        int32_t gainedXp = PlayerXp() - xp, gainedKarma = PlayerKarma() - karma;
        if (gainedXp || gainedKarma)
            m_progress->Expect(gainedXp, gainedKarma);   // friends get our totals (progress.cpp)
        LOG_INFO("Dialogue: ran %s's line %08X (\"%s\", %s) said by %s, \"player\" in it %s; %zu things sent to "
            "their game, %d item kinds put back, %d XP, %d karma%s", m_coop->NameOf(player).c_str(), line.info,
            TopicInfoPrompt(info).c_str(), line.onEnd ? "end" : "start", Name(speaker),
            !standIn ? "still our player (no stand-in here)" : swapped ? "their stand-in" : "not named",
            theirs.size(), putBack, gainedXp, gainedKarma, screen ? "; its screen is theirs" : "");
    }

    void Dialogue::LabRun(uint32_t info, bool onEnd, uint32_t speaker)
    {
        if (g_dialogue && g_dialogue->m_coop)
            g_dialogue->RunForFriend(1, {info, onEnd, speaker, 0, {}});
    }

    bool Dialogue::LabOwnLine(uint32_t info, bool onEnd, TESObjectREFR* speaker)
    {
        void* line = TopicInfo(info);
        if (!g_dialogue || !g_dialogue->m_coop || !g_dialogue->m_coop->InGame() || !line || !speaker)
            return false;
        if (g_dialogue->m_coop->GetRole() == coop::Role::Host)
            g_dialogue->RunHostsOwn(line, onEnd ? 1 : 0, speaker);
        else
            g_dialogue->RunOwn(line, onEnd ? 1 : 0, speaker);
        return true;
    }

    void Dialogue::LabOwnActivate()
    {
        if (g_dialogue)
            g_dialogue->m_lastActivate = GetTickCount();
    }

    void Dialogue::Update(uint32_t now)
    {
        m_thread = GetCurrentThreadId();
        if (!m_coop || !m_coop->InGame())
        {
            m_openSince = 0;
            m_reportedTalking = false;
            m_reportedNpc = 0;
            m_talkLog.Clear();
            ShowTalk({});
            m_answers.clear();
            m_takings.Clear();
            m_wait.Forget();
            m_endedEarly = nullptr;
            return;
        }
        bool host = m_coop->GetRole() == coop::Role::Host;
        if (IsControlPressed(layout::kControlActivate))
            m_lastActivate = now;
        bool open = InDialogue();
        TESObjectREFR* partner = open ? DialoguePartner() : nullptr;
        if (!host)
        {
            for (uint16_t seq : m_coop->TakeLineAnswers())
                m_wait.Answered(seq);
            if (open)
                HookConversationScreen();
            else if (m_openSince)
            {
                m_wait.Forget();
                m_endedEarly = nullptr;
            }
        }
        if (!open)
        {
            if (m_openSince)
                m_lineStarted = nullptr;
            if (m_openSince && m_ours && !m_closed)
                m_afterOurs = true;
            if (m_afterOurs && InMenu())
                m_lastActivate = now;
            else
                m_afterOurs = false;
            m_openSince = 0;
            m_closed = false;
            m_greetDecided = false;
            m_handingOff = false;
        }
        else if (!m_openSince)
        {
            m_openSince = now ? now : 1;
            bool sent = SentByOwnUse(partner, true) || (!host && TakeSceneTalk());
            m_ourPlayerStarted = now - m_lastActivate <= kOurConversationMs || OwnUseHoldsControls() || sent;
            if (!host && !m_ourPlayerStarted && HostSentGreeting(partner, now))
            {
                m_ourPlayerStarted = true;
                m_hostGreetUntil = 0;
                LOG_INFO("Dialogue: %s's greeting, given to us by the host's game: ours", Name(partner));
            }
            if (host && !m_ourPlayerStarted && partner)
            {
                if (!m_greetDecided)
                    DecideGreeting(partner, now);
                m_handingOff = m_greetTo != m_coop->MyPlayerId();
            }
            m_ours = host || m_ourPlayerStarted;
            LOG_INFO("Dialogue: a conversation with %s (%08X) opened (%s)", partner ? Name(partner) : "?",
                partner ? RefId(partner) : 0, m_ourPlayerStarted ? "ours" : "an NPC started it");
            if (!host && partner && m_npcs->IsHeld(RefId(partner)))
            {
                m_closed = true;
                ++m_closedCount;
                uint32_t topic = DialogueTopic();   // gone with the menu
                CloseMenu();
                LOG_INFO("Dialogue: %s (%08X) is held here (not in the host's game here yet); conversation closed",
                    Name(partner), RefId(partner));
                if (coop::SearchPlaceOfGuard(RefId(partner)) >= 0)
                {
                    m_heldGreet = RefId(partner);
                    m_heldGreetTopic = topic;
                    m_heldGreetUntil = now + kHeldGreetMs;
                    LOG_INFO("Dialogue: they stop whoever comes in; they ask again once they are here (topic %08X)",
                        m_heldGreetTopic);
                }
                else
                    Notify(kNotHereYet);
            }
            uint32_t greeter = !host && !m_closed && !m_ourPlayerStarted ? HostRef(partner) : 0;
            if (greeter && m_greetAsks.MayAsk(greeter, now))
            {
                m_coop->AskGreet(greeter);
                LOG_INFO("Dialogue: %s (%08X) greeted us here; asked the host's game whether it's ours",
                    Name(partner), greeter);
            }
            uint8_t leader = 0;
            uint32_t ref = partner ? HostRef(partner) : 0;
            if (!host && !m_closed && m_ours && ref && m_coop->CompanionLeader(ref, leader) &&
                !(ref == m_talkAllowed && now < m_talkAllowedUntil))
            {
                m_closed = true;
                CloseMenu();
                m_companionAsk = ref;
                LOG_INFO("Dialogue: %s is a companion; asking what to tell it", Name(partner));
            }
        }

        bool inScreen = !open && m_afterOurs && m_reportedTalking;
        bool talking = (open && m_ours && !m_closed && !m_handingOff) || inScreen;
        uint32_t npc = inScreen ? m_reportedNpc : talking ? HostRef(partner) : 0;
        if (talking != m_reportedTalking || npc != m_reportedNpc)
        {
            m_coop->SetMyConversation(talking, npc);
            m_reportedTalking = talking;
            m_reportedNpc = npc;
        }

        if (open && !m_closed && host && m_leaving && !m_ourPlayerStarted)
        {
            m_closed = true;
            ++m_closedCount;
            CloseMenu();
            LOG_INFO("Dialogue: %s (%08X) started a conversation with us as the group leaves; closed",
                partner ? Name(partner) : "?", partner ? RefId(partner) : 0);
        }
        if (open && !m_closed && now - m_openSince >= kSettleConversationMs &&
            (!m_ours || !m_coop->MayTalk() || m_handingOff))
        {
            m_closed = true;
            ++m_closedCount;
            CloseMenu();
            GiveBackOwnUseControls("a conversation was closed on us");
            if (m_handingOff)
                LOG_INFO("Dialogue: %s's greeting is another player's; ours closed", partner ? Name(partner) : "?");
            else if (m_ours)
            {
                std::string who = m_coop->NameOf(m_coop->Talk().Talker());
                LOG_INFO("Dialogue: %s is talking; our conversation closed", who.c_str());
                Notify((who + " is already talking to someone. One conversation at a time.").c_str());
            }
            else
                LOG_INFO("Dialogue: an NPC started a conversation with us; closing it (the host's game runs those)");
        }

        UpdateGreetings(host, now);
        if (host)
        {
            // the lines run in the last frame: the quests they changed were looked at and sent just before this
            for (const auto& [player, seq] : m_answers)
                m_coop->AnswerLine(player, seq);
            m_answers.clear();
            for (const coop::Coop::DialogueLineFrom& l : m_coop->TakeDialogueLines())
            {
                RunForFriend(l.playerId, l.line);
                if (l.line.seq)
                    m_answers.push_back({l.playerId, l.line.seq});
            }
        }
        Subtitles(open && talking && m_coop->MayTalk(), partner, now);

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && (m_linesSent || m_linesRun || m_linesSkipped || m_closedCount || m_subtitlesSent ||
                m_subtitlesShown || m_subtitlesFar || m_linesSaid))
                LOG_INFO("Dialogue: %u lines sent to the host, %u friends' lines run, %u not run here, %u "
                    "conversations closed; spoken lines: %u sent, %u said here, %u as subtitles only, %u too far "
                    "away, %u stopped", m_linesSent, m_linesRun, m_linesSkipped, m_closedCount, m_subtitlesSent,
                    m_linesSaid, m_subtitlesShown, m_subtitlesFar, m_stops);
            m_nextLog = now + 60000;
            m_linesSent = m_linesRun = m_linesSkipped = m_closedCount = 0;
            m_subtitlesSent = m_subtitlesShown = m_subtitlesFar = m_linesSaid = m_stops = 0;
        }
    }

    uint8_t Dialogue::ClosestPlayerTo(TESObjectREFR* npc) const
    {
        uint8_t me = m_coop->MyPlayerId();
        coop::Pose at;
        uint32_t ref = npc ? RefId(npc) : 0;
        if (!ref || (ref >> 24) == 0xFF || !GetPose(npc, at))
            return me;
        std::vector<coop::PlayerAt> players;
        coop::PlayerAt p;
        p.id = me;
        if (GetPose(Player(), p.pose))
            players.push_back(p);
        for (const auto& [id, remote] : m_coop->Remotes())
        {
            coop::PlayerAt r;
            r.id = id;
            if (!remote.Downed() && remote.motion.Newest(r.pose))
                players.push_back(r);
        }
        uint8_t closest = me;
        return coop::ClosestPlayer(at, players, closest) ? closest : me;
    }

    void Dialogue::DecideGreeting(TESObjectREFR* npc, uint32_t now)
    {
        m_greetDecided = true;
        uint8_t me = m_coop->MyPlayerId();
        const coop::TalkLock& talk = m_coop->Talk();
        uint8_t talkingTo = talk.Npc() == RefId(npc) ? talk.Talker() : coop::Greetings::kNobody;
        // we just came through the guard's door
        if (talkingTo == coop::Greetings::kNobody && SearchGreets(npc, coop::Greetings::kNobody) == me)
        {
            m_greetTo = me;
            return;
        }
        m_greetTo = m_greetings.HostGreeted(RefId(npc), me, SearchGreets(npc, ClosestPlayerTo(npc)), now,
            talkingTo);
        if (m_greetTo == me)
            return;
        if (m_greetTo == coop::Greetings::kNobody)
            return LOG_INFO("Dialogue: %s (%08X) greeted us while talking to another player, or just after greeting "
                "them; not ours", Name(npc), RefId(npc));
        m_coop->SendGreet(m_greetTo, RefId(npc));
        LOG_INFO("Dialogue: %s (%08X) greeted us; %s is closer: their greeting (ours closes)", Name(npc), RefId(npc),
            m_coop->NameOf(m_greetTo).c_str());
    }

    bool Dialogue::HostSentGreeting(TESObjectREFR* npc, uint32_t now) const
    {
        return npc && m_hostGreet && RefId(npc) == m_hostGreet && static_cast<int32_t>(m_hostGreetUntil - now) > 0;
    }

    void Dialogue::UpdateGreetings(bool host, uint32_t now)
    {
        constexpr uint32_t kHostGreetMs = 15000;
        if (host)
        {
            for (const coop::Coop::GreetAskFrom& a : m_coop->TakeGreetAsks())
            {
                TESObjectREFR* npc = LookupRef(a.npc);
                if (!npc || !IsActor(npc))
                    continue;
                uint8_t closest = SearchGreets(npc, ClosestPlayerTo(npc));
                bool talking = m_coop->Talk().Busy();
                std::string who = m_coop->NameOf(a.playerId);
                if (m_greetings.FriendAsks(a.npc, a.playerId, closest, talking, now))
                {
                    m_coop->SendGreet(a.playerId, a.npc);
                    LOG_INFO("Dialogue: %s (%08X) greeted %s in their game; they're the closest: theirs", Name(npc),
                        a.npc, who.c_str());
                    continue;
                }
                std::string why = closest != a.playerId ? m_coop->NameOf(closest) + " is closer" :
                    talking ? "someone is talking" : "its greeting just went to someone";
                LOG_INFO("Dialogue: %s (%08X) greeted %s in their game; not theirs (%s)", Name(npc), a.npc, who.c_str(),
                    why.c_str());
            }
            for (const FriendsTalk& t : TakeFriendsTalks())
            {
                TESObjectREFR* npc = LookupRef(t.npc);
                uint8_t me = m_coop->MyPlayerId();
                uint8_t to = t.patient != coop::DoctorPatients::kHost ? t.patient : npc ? ClosestPlayerTo(npc) : me;
                if (!npc || to == me)
                {
                    LOG_INFO("Dialogue: %08X's script starts a talk where only a friend is, but no friend can have it",
                        t.npc);
                    continue;
                }
                // not twice: their own game may have started it already, and asked
                if (m_greetings.HostGreeted(t.npc, me, to, now) == coop::Greetings::kNobody)
                    continue;
                m_coop->SendGreet(to, t.npc, t.topic);
                LOG_INFO("Dialogue: %s (%08X) starts a talk where only a friend is (topic %08X): %s's", Name(npc), t.npc,
                    t.topic, m_coop->NameOf(to).c_str());
            }
            return;
        }
        constexpr uint32_t kPendingGreetMs = 5000;
        for (const net::Greet& g : m_coop->TakeGreets())
        {
            m_pendingGreet = g.npc;
            m_pendingGreetTopic = g.topic;
            m_pendingGreetUntil = now + kPendingGreetMs;
        }
        uint32_t topic = 0;
        if (TESObjectREFR* talker = TakeOwnUseTalk(topic))
        {
            m_ownTalk = RefId(talker);
            m_ownTalkTopic = topic;
            m_ownTalkUntil = now + kPendingGreetMs;
        }
        if (m_ownTalk && !InMenu())
        {
            TESObjectREFR* talker = LookupRef(m_ownTalk);
            if (talker && IsActor(talker) && !IsDead(talker) && Is3DLoaded(talker))
            {
                m_lastActivate = now;
                OpenConversation(talker, m_ownTalkTopic);
                LOG_INFO("Dialogue: %s talks to us where they stand (our own use sent them; topic %08X)", Name(talker),
                    m_ownTalkTopic);
            }
            m_ownTalk = 0;
        }
        else if (m_ownTalk && static_cast<int32_t>(m_ownTalkUntil - now) <= 0)
            m_ownTalk = 0;
        if (m_heldGreet && !m_npcs->IsHeld(m_heldGreet) && !InMenu())
        {
            // A guard who takes weapons greets us once: they say it now. Some ask under a topic of their own (Gomorrah's).
            m_pendingGreet = m_heldGreet;
            m_pendingGreetTopic = m_heldGreetTopic;
            m_pendingGreetUntil = now + kPendingGreetMs;
            m_heldGreet = 0;
        }
        else if (m_heldGreet && static_cast<int32_t>(m_heldGreetUntil - now) <= 0)
            m_heldGreet = 0;
        if (!m_pendingGreet)
            return;
        TESObjectREFR* npc = m_npcs->OurRefOf(m_pendingGreet);
        if (!npc || !IsActor(npc) || IsDead(npc))
        {
            LOG_INFO("Dialogue: the host's game gave us %08X's greeting, but it isn't here", m_pendingGreet);
            m_pendingGreet = 0;
            return;
        }
        if (InMenu())
        {
            if (m_pendingGreetTopic && m_openSince && DialoguePartner() == npc)
            {
                LOG_INFO("Dialogue: the host's game gave us %s's talk; we have it already", Name(npc));
                m_pendingGreet = 0;
            }
            else if (static_cast<int32_t>(m_pendingGreetUntil - now) <= 0)
            {
                LOG_INFO("Dialogue: the host's game gave us %s's greeting; we stayed in a menu, so not now",
                    Name(npc));
                m_pendingGreet = 0;
            }
            return;
        }
        m_hostGreet = RefId(npc);
        m_hostGreetUntil = now + kHostGreetMs;
        OpenConversation(npc, m_pendingGreetTopic);
        LOG_INFO("Dialogue: the host's game gave us %s's (%08X) greeting: it talks to us (topic %08X)", Name(npc),
            m_pendingGreet, m_pendingGreetTopic);
        m_pendingGreet = 0;
    }

    void Dialogue::Subtitles(bool talking, TESObjectREFR* partner, uint32_t now)
    {
        constexpr uint32_t kStartTalkingMs = 1000;
        Spoken spoken = talking ? SpokenNow() : Spoken{};
        // The game can put a new line where the last one was in memory (found by joschi127)
        bool newLine = spoken.id != m_lastSpoken || spoken.info != m_lastSpokenInfo ||
            spoken.response != m_lastSpokenResponse;
        if (talking && spoken.id && newLine && *spoken.text)
        {
            m_lastSpoken = spoken.id;
            m_lastSpokenInfo = spoken.info;
            m_lastSpokenResponse = spoken.response;
            if (uint32_t speaker = HostRef(partner))
            {
                if (m_replyInfo && (spoken.info != m_replyInfo || spoken.response <= m_replyResponse))
                {
                    std::string said = PlayerReplyText(spoken.topic, spoken.info);
                    if (!said.empty())
                    {
                        net::Subtitle r;
                        r.speaker = speaker;
                        r.reply = true;
                        r.topic = spoken.topic;
                        r.info = spoken.info;
                        r.response = static_cast<uint8_t>(spoken.response);
                        r.text = said;
                        m_coop->ShareSubtitle(r);
                        LOG_DEBUG("Dialogue: we say \"%s\" (line %08X; shared)", said.c_str(), spoken.info);
                    }
                }
                m_replyInfo = spoken.info;
                m_replyResponse = spoken.response;
                net::Subtitle s;
                s.speaker = speaker;
                s.topic = spoken.topic;
                s.info = spoken.info;
                s.response = static_cast<uint8_t>(spoken.response);
                s.text = spoken.text;
                m_coop->ShareSubtitle(s);
                m_spokenSpeaker = speaker;
                m_spokenAt = now;
                m_sawTalking = false;
                m_spokenLive = true;
                ++m_subtitlesSent;
                LOG_DEBUG("Dialogue: %s says \"%s\" (line %08X response %d; shared)", Name(partner), spoken.text,
                    spoken.info, spoken.response);
            }
        }
        if (m_spokenLive)
        {
            bool saying = talking && IsTalking(partner);
            m_sawTalking = m_sawTalking || saying;
            if (!talking || (m_sawTalking && !saying))
            {
                net::Subtitle s;
                s.speaker = m_spokenSpeaker;
                s.stop = true;
                m_coop->ShareSubtitle(s);
                m_spokenLive = false;
                LOG_DEBUG("Dialogue: stopped talking (shared)");
            }
            else if (!m_sawTalking && now - m_spokenAt > kStartTalkingMs)
                m_spokenLive = false;
        }
        if (!talking)
            m_lastSpoken = 0, m_lastSpokenInfo = 0, m_lastSpokenResponse = 0, m_replyInfo = 0, m_replyResponse = 0;

        bool host = m_coop->GetRole() == coop::Role::Host;
        coop::Pose me, at;
        bool placed = GetPose(Player(), me);
        const TalkLogSettings& log = m_talkLogSettings;
        auto within = [&](const net::Subtitle& s, float distance) -> TESObjectREFR* {
            TESObjectREFR* speaker = host ? LookupRef(s.speaker) : m_npcs->OurRefOf(s.speaker);
            return placed && speaker && GetPose(speaker, at) && coop::Within(me, at, distance) ? speaker : nullptr;
        };
        for (const net::Subtitle& s : m_coop->TakeSubtitles())
        {
            if (s.reply)
            {
                if (log.on && within(s, static_cast<float>(log.range)))
                    m_talkLog.Add(coop::TalkLine(m_coop->NameOf(s.playerId), s.text), now);
                continue;
            }
            if (s.stop)
            {
                if (s.speaker == m_heardSpeaker)
                {
                    StopSound(m_heard);
                    EndSubtitle(m_heardText);
                    ++m_stops;
                }
                continue;
            }
            StopSound(m_heard);
            EndSubtitle(m_heardText);
            m_heardText = s.text;
            if (TESObjectREFR* who = log.on ? within(s, static_cast<float>(log.range)) : nullptr)
                m_talkLog.Add(coop::TalkLine(Name(who), s.text), now);
            TESObjectREFR* speaker = within(s, coop::kSamePlaceDistance);
            if (!speaker)
            {
                ++m_subtitlesFar;
                continue;
            }
            m_heardSpeaker = s.speaker;
            const char* name = Name(speaker);
            if (s.info && SayLine(speaker, s.topic, s.info, s.response, m_heard))
                ++m_linesSaid;
            else
            {
                m_heardText = *name ? std::string(name) + ": " + s.text : s.text;
                ShowSubtitle(speaker, m_heardText.c_str());
                ++m_subtitlesShown;
            }
            LOG_DEBUG("Dialogue: %s's conversation: %s says \"%s\" (line %08X response %u; sound %08X)",
                m_coop->NameOf(s.playerId).c_str(), name, s.text.c_str(), s.info, s.response, m_heard.id);
        }
        if (!log.on)
            m_talkLog.Clear();
        m_talkLog.Configure(static_cast<size_t>(log.lines), static_cast<uint32_t>(log.seconds) * 1000);
        ShowTalk(m_talkLog.Update(now));
    }

    void Dialogue::ShowTalk(const std::vector<coop::TalkLog::Shown>& lines)
    {
        const TalkLogSettings& log = m_talkLogSettings;
        TalkLogLook look;
        look.scale = log.size / 100.0f;
        look.gap = static_cast<float>(log.gap);
        look.place = log.place;
        look.xPercent = static_cast<float>(log.x);
        look.yPercent = static_cast<float>(log.y);
        look.width = static_cast<float>(log.width);
        look.alignRight = log.alignRight;
        look.dividers = log.dividers;
        look.style = log.style;
        look.hudColor = log.hudColor;
        look.red = log.red;
        look.green = log.green;
        look.blue = log.blue;
        if (!log.preview)
        {
            ShowTalkLog(lines, look);
            return;
        }
        if (m_talkPreview.size() != static_cast<size_t>(std::clamp(log.lines, 0, static_cast<int>(coop::TalkLog::kMostLines))))
            m_talkPreview = coop::TalkLogPreview(log.lines);
        ShowTalkLog(m_talkPreview, look);
    }
}
