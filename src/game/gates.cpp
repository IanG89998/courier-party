// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/gates.h"
#include "coop/clock.h"
#include "coop/coop.h"
#include "game/companions.h"
#include "game/game.h"
#include "game/inspector.h"
#include "game/internal.h"
#include "game/triggers.h"
#include "nvse/GameScript.h"

namespace game
{
    namespace
    {
        using Phase = net::GatePhase;
        using Ready = net::GateReady;
        using Where = net::GateWhere;
        using Why = net::GateWhy;

        constexpr int kGateQuestion = 16;
        constexpr float kThere = 120;              // from the spot of the one who asked
        constexpr float kThereToTalk = 300;
        constexpr uint32_t kTalkedMs = 5000;       // whose last line it was
        constexpr uint32_t kUsedMs = 1000;
        constexpr uint32_t kNobodyAsksMs = 15000;
        constexpr uint32_t kHostAsksMs = 8000;     // a scene that waits, when nobody who talked asks for it
        constexpr uint32_t kHostAsksAgainMs = 120000;
        constexpr uint32_t kStartedLateMs = 3000;
        constexpr uint32_t kSayEveryMs = 250;
        constexpr uint32_t kStepEveryMs = 2000;
        constexpr uint32_t kReleasedMs = 60000;    // for the script to run; its quest stage says so sooner
        constexpr uint32_t kBoxAfterMs = 700;      // no box that closes again at once

        struct Place
        {
            uint32_t ref = 0, quest = 0, script = 0;   // 0: that DLC isn't here
            bool in = false, asked = false;        // in: our player stands in the box, or has just talked to them
            uint32_t talkedAt = 0, heldAt = 0;     // talkedAt: or used it
            uint32_t releasedUntil = 0;
            uint32_t hostAsksAt = 0, afterAt = 0;  // the host's, for those that wait
        };
        Place g_places[coop::kGateCount];
        std::atomic<uint32_t> g_held[coop::kGateCount];
        // a last line's script can run in the same frame, before we look again: these are kept from it all along
        std::atomic<bool> g_guarded[coop::kGateCount];
        bool g_found = false;
        bool g_known = false;                      // we have seen the host's state since the last load
        net::GateState g_last;
        uint32_t g_since = 0, g_nextSay = 0, g_nextStep = 0;
        bool g_boxOpen = false, g_answered = false, g_down = false;
#ifdef NVCOOP_LAB
        int g_labButton = -1;
#endif

        void FindPlaces()
        {
            std::vector<std::string> order = LoadOrder();
            if (order.empty())
                return;
            g_found = true;
            for (uint8_t i = 0; i < coop::kGateCount; ++i)
                for (size_t f = 0; f < order.size() && f < 0xFF; ++f)
                    if (_stricmp(order[f].c_str(), coop::kGates[i].file) == 0)
                    {
                        g_places[i].ref = static_cast<uint32_t>(f) << 24 | coop::kGates[i].ref;
                        g_places[i].quest = coop::kGates[i].quest ? static_cast<uint32_t>(f) << 24 | coop::kGates[i].quest : 0;
                        g_places[i].script = coop::kGates[i].script ? static_cast<uint32_t>(f) << 24 | coop::kGates[i].script : 0;
                        LOG_INFO("Gate: %s starts at %08X", coop::kGates[i].what, g_places[i].ref);
                    }
        }

        ScriptLocal* VarOf(uint32_t id, const char* name)
        {
            const TESForm* form = LookupForm(id);
            const bool quest = form && form->typeID == kFormType_TESQuest;
            TESObjectREFR* ref = quest ? nullptr : LookupRef(id);
            const void* extra = ref ? ExtraOf(ref, layout::kExtraScript) : nullptr;
            auto* values = quest ? At<ScriptEventList*>(form, layout::kQuestLocals) :
                extra ? At<ScriptEventList*>(extra, layout::kExtraScriptEventList) : nullptr;
            auto* script = quest && values ? values->m_script : extra ? At<Script*>(extra, layout::kExtraScriptScript) : nullptr;
            if (!script || !values || !values->m_vars)
                return nullptr;
            for (auto v = script->varList.Begin(); !v.End(); ++v)
                if (*v && v->name.m_data && _stricmp(v->name.m_data, name) == 0)
                    for (auto it = values->m_vars->Begin(); !it.End(); ++it)
                        if (*it && it->id == v->idx)
                            return *it;
            return nullptr;
        }

        using Kind = coop::GateKind;
        Kind KindOf(uint8_t gate) { return coop::kGates[gate].kind; }
        // a last line has already been said, and must be taken back if it comes to nothing
        bool IsTalk(uint8_t gate) { return KindOf(gate) == Kind::Talk || KindOf(gate) == Kind::Quest; }

        uint8_t* RunningFlags(uint32_t quest)
        {
            TESForm* form = quest ? LookupForm(quest) : nullptr;
            return form && form->typeID == kFormType_TESQuest ? reinterpret_cast<uint8_t*>(form) + layout::kQuestFlags : nullptr;
        }

        bool Applies(uint8_t gate)
        {
            const Place& p = g_places[gate];
            if (!p.ref)
                return false;
            const char* name = KindOf(gate) == Kind::Talk ? "bSaveGame" : coop::kGates[gate].var;
            const ScriptLocal* var = name ? VarOf(p.quest ? p.quest : p.ref, name) : nullptr;
            switch (KindOf(gate))
            {
            case Kind::Talk:
                return var && var->data == 1;
            case Kind::Quest:
            {
                const uint8_t* flags = RunningFlags(p.quest);
                return flags && (*flags & 1) && (!var || var->data == coop::kGates[gate].value);
            }
            case Kind::Use:
            {
                const coop::GateId& g = coop::kGates[gate];
                if (name && !(var && var->data == g.value) || g.ready && !IsQuestStageDone(p.quest, g.ready) ||
                    g.over && IsQuestStageDone(p.quest, g.over))
                    return false;
                TESObjectREFR* ref = LookupRef(p.ref);
                return ref && GameSaysLocked(ref) != 1;
            }
            case Kind::Enter:
            {
                const coop::GateId& g = coop::kGates[gate];
                const TESObjectREFR* ref = LookupRef(p.ref);
                return ref && IsEnabled(ref) && (!name || var && var->data == g.value) &&
                    (!g.ready || IsQuestStageDone(p.quest, g.ready)) && (!g.over || !IsQuestStageDone(p.quest, g.over));
            }
            case Kind::Walk:
                return p.in;
            default:
                break;
            }
            return IsQuestStageDone(p.quest, coop::kGates[gate].ready) &&
                !IsQuestStageDone(p.quest, coop::kGates[gate].over);
        }

        // as before their last line: they can be asked again, and our player can move
        void TakeBack(uint8_t gate)
        {
            if (!Applies(gate))
                return;
            if (coop::kGates[gate].waits)
            {
                Place& p = g_places[gate];   // talking to them asks again
                p.asked = p.in = false;
                p.talkedAt = 0;
                p.hostAsksAt = GetTickCount() + kHostAsksAgainMs;
            }
            else if (KindOf(gate) == Kind::Quest)
            {
                if (uint8_t* flags = RunningFlags(g_places[gate].quest))
                    *flags &= ~1;
            }
            else
                for (const char* name : {"bSaveGame", "nSaveEvent", "bEndGameButton"})
                    if (ScriptLocal* v = VarOf(g_places[gate].ref, name))
                        v->data = 0;
            if (PlayerDisabledControls() && !g_down)
                SetPlayerControls(true);
            LOG_INFO("Gate: %08X's last line is taken back here%s", g_places[gate].ref,
                coop::kGates[gate].waits ? "; its script waits" : "");
        }

        bool Open(const net::GateState& s)
        {
            return s.phase == Phase::Waiting || s.phase == Phase::Asking || s.phase == Phase::Bringing;
        }

        Where WhereAmI(const net::GateState& s)
        {
            coop::Pose me, spot;
            if (!GetPose(Player(), me))
                return Where::Far;
            spot.space = s.spot.space;
            spot.x = s.spot.x;
            spot.y = s.spot.y;
            spot.z = s.spot.z;
            if (KindOf(s.gate) != Kind::Box ? coop::Within(me, spot, kThereToTalk) :
                coop::Within(me, spot, kThere) && g_places[s.gate].in)
                return Where::There;
            return coop::SamePlace(me, spot) ? Where::Near : Where::Far;
        }

        Ready HowAmI(const coop::Coop& coop, const net::GateState& s, bool down)
        {
            if (InLoadingScreen())
                return Ready::Loading;
            const TESForm* place = LookupForm(s.spot.space);
            if (!g_places[s.gate].ref || !place ||
                (place->typeID != kFormType_TESObjectCELL && place->typeID != kFormType_TESWorldSpace))
                return Ready::NoPlace;
            if (down)
                return Ready::Down;
            if (InCombat(Player()) || coop.HostSaysFighting())   // a friend's enemies are the host's to know
                return Ready::Fighting;
            // the last line may have taken the controls of others than the one who talked
            return InDialogue() || InMenu() || (PlayerDisabledControls() && !Applies(s.gate)) ? Ready::Busy : Ready::Free;
        }

        void CloseBox()
        {
            if (g_boxOpen)
                DropQuestion(kGateQuestion);
            g_boxOpen = false;
        }

        std::string Capital(std::string s)
        {
            s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
            return s;
        }

        std::string WhyNot(const coop::Coop& coop, const net::GateState& s)
        {
            bool me = s.who == coop.MyPlayerId();
            std::string who = me ? "you" : coop.NameOf(s.who), is = who + (me ? " are " : " is ");
            switch (s.why)
            {
            case Why::SaidNo: return who + " said no";
            case Why::NoAnswer: return who + " didn't answer";
            case Why::Fighting: return is + "in a fight";
            case Why::Down: return is + "down";
            case Why::Loading: return (me ? "your" : who + "'s") + " game is loading";
            case Why::NoPlace: return who + " can't get there: that place isn't in " + (me ? "your" : "their") + " game";
            case Why::WaitedTooLong: return is + "still busy";
            case Why::CalledOff: return who + " called it off";
            case Why::Left: return who + " left the game";
            case Why::NotThere: return who + " didn't get there";
            default: return "something went wrong";
            }
        }

        void Changed(coop::Coop& coop, const net::GateState& s, uint32_t now)
        {
            CloseBox();
            const std::string what = coop::kGates[s.gate].what;
            const bool host = coop.GetRole() == coop::Role::Host;
            if (s.run != g_last.run)
                g_answered = false;
            g_since = now;
            g_nextSay = g_nextStep = 0;
            LOG_INFO("Gate: %s, phase %d, reason %d", what.c_str(), static_cast<int>(s.phase), static_cast<int>(s.why));
            if (s.phase == Phase::Bringing)
                Notify(("Bringing everyone together for " + what).c_str());
            else if (s.phase == Phase::Started)
            {
                if (KindOf(s.gate) != Kind::Box && !host)   // the host's game does it for all
                {
                    if (IsTalk(s.gate))
                        TakeBack(s.gate);
                    if (KindOf(s.gate) == Kind::Talk)
                        Notify((coop.NameOf(coop::kHostPlayerId) + " gets the last question before " + what).c_str());
                }
                else
                {
                    g_places[s.gate].releasedUntil = now + kReleasedMs;
                    g_held[s.gate] = 0;
                    g_guarded[s.gate] = false;
                    if (KindOf(s.gate) == Kind::Use)
                        ActivateAsPlayer(LookupRef(g_places[s.gate].ref));
                    if (KindOf(s.gate) == Kind::Enter)
                        StepInAgain(LookupRef(g_places[s.gate].ref));
                    if (KindOf(s.gate) == Kind::Walk)
                        OrrisWalks(coop, true);
                }
            }
            else if (s.phase == Phase::Stopped)
            {
                Notify((Capital(what) + (coop::kGates[s.gate].waits ? " waits: " : " doesn't start: ") +
                    WhyNot(coop, s)).c_str());
                if (IsTalk(s.gate))
                    TakeBack(s.gate);
                if (KindOf(s.gate) == Kind::Walk && host)
                    OrrisWalks(coop, false);
                if (int caps = coop::kGates[s.gate].caps; caps < 0 && s.by == coop.MyPlayerId())
                    ChangeItem(Player(), ids::kCaps, -caps);
                else if (caps && s.by == coop.MyPlayerId())
                {
                    static Script* s_take = nullptr;
                    if (!s_take)
                        s_take = Compile("take caps", "int iCaps\nBegin Function {iCaps}\n  RemoveItem Caps001 iCaps 1\nEnd\n");
                    if (s_take && Player())
                        g_scripts->CallFunctionAlt(s_take, Player(), 1, static_cast<uint32_t>(caps));
                }
            }
        }

        void ShowBox(coop::Coop& coop, const net::GateState& s, uint32_t now)
        {
            bool mine = s.by == coop.MyPlayerId();
            const std::string what = coop::kGates[s.gate].what;
            if (g_boxOpen)
            {
                int choice = TakeChoice(kGateQuestion);
#ifdef NVCOOP_LAB
                if (choice == -1 && g_labButton >= 0)
                {
                    choice = std::exchange(g_labButton, -1);
                    DropQuestion(kGateQuestion);
                }
#endif
                if (choice == -1)
                    return;
                g_boxOpen = false;
                if (choice < 0)   // it never came up: another menu was in the way
                    return;
                net::GateSay say;
                say.gate = s.gate;
                say.word = mine ? net::GateWord::CallOff : choice == 0 ? net::GateWord::Yes : net::GateWord::No;
                g_answered = true;
                coop.SayAtGate(say);
                return;
            }
            if (g_answered || QuestionOpen() || now - g_since < (mine ? kBoxAfterMs : 0))
                return;
            if (mine && s.phase != Phase::Bringing)
            {
                std::string text = Capital(what) + " takes everyone at once. ";
                text += s.phase == Phase::Asking ? "Asking the others to come." :
                    s.who == s.by ? "Waiting for the others." : "Waiting until " + coop.NameOf(s.who) + " is free.";
                g_boxOpen = AskChoice(text, {"Call it off"}, kGateQuestion);
            }
            else if (!mine && s.phase == Phase::Asking && WhereAmI(s) == Where::Far)
                g_boxOpen = AskChoice(coop.NameOf(s.by) + " is about to start " + what + ". It takes everyone at once. "
                    "Start it now? You will be brought there.", {"Yes", "Not now"}, kGateQuestion);
        }
    }

    bool GateHoldsScript(const TESObjectREFR* owner)
    {
        if (!owner)
            return false;
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
            if ((KindOf(i) == Kind::Box || KindOf(i) == Kind::Enter) && owner->refID == g_held[i].load(std::memory_order_relaxed) ||
                KindOf(i) == Kind::Talk && g_guarded[i].load(std::memory_order_relaxed) && owner->refID == g_places[i].ref &&
                Applies(i))
                return true;
        return false;
    }

    bool GateHoldsQuest(uint32_t script)
    {
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
            if (KindOf(i) == Kind::Quest && g_guarded[i].load(std::memory_order_relaxed) && g_places[i].script == script)
            {
                const ScriptLocal* begun = VarOf(g_places[i].quest, coop::kGates[i].var);
                return !begun || begun->data == coop::kGates[i].value;
            }
        return false;
    }

    bool GateHoldsUse(const TESObjectREFR* ref)
    {
        for (uint8_t i = 0; ref && i < coop::kGateCount; ++i)
            if (KindOf(i) == Kind::Use && ref->refID == g_held[i].load(std::memory_order_relaxed))
                return true;
        return false;
    }

    void TalkedAtGate(const TESObjectREFR* speaker)
    {
        for (uint8_t i = 0; speaker && i < coop::kGateCount; ++i)
            if (IsTalk(i) && g_places[i].ref == speaker->refID)
                g_places[i].talkedAt = GetTickCount();
    }

    bool IsGateRef(uint32_t ref)
    {
        if (!g_found)
            FindPlaces();
        for (const Place& p : g_places)
            if (p.ref && p.ref == ref)
                return true;
        return false;
    }

    void SaidAtGate(uint32_t line)
    {
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
            if (KindOf(i) == Kind::Walk && g_places[i].ref && coop::kGates[i].line == line)
            {
                g_places[i].talkedAt = GetTickCount();
                g_places[i].asked = false;
            }
    }

    void UsedGate(uint32_t ref)
    {
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
            if (KindOf(i) == Kind::Use && g_places[i].ref && g_places[i].ref == ref)
            {
                g_places[i].talkedAt = GetTickCount();
                g_places[i].asked = false;
            }
    }

    void StoodInGate(uint32_t box, bool in)
    {
        for (Place& p : g_places)
            if (Kind kind = KindOf(static_cast<uint8_t>(&p - g_places)); p.ref && p.ref == box &&
                (kind == Kind::Box || kind == Kind::Enter))
            {
                p.in = in;
                p.asked = p.asked && in;   // stepping out and in asks again
            }
    }

    namespace
    {
        // The host's: a scene that waits starts by itself when its quest was begun by something a friend did alone, and
        // is asked for when nobody who talked does (they left, or our game loaded)
        bool HostAsks(uint8_t gate, bool applies, bool open, uint32_t now)
        {
            const coop::GateId& g = coop::kGates[gate];
            Place& p = g_places[gate];
            if (g.after && !applies)
            {
                const uint8_t* flags = RunningFlags(p.quest);
                const ScriptLocal* var = VarOf(p.quest, g.var);
                const bool late = flags && !(*flags & 1) && (!var || var->data == g.value) &&
                    IsQuestStageDone((p.quest & 0xFF000000) | g.after, 100);
                if (!late)
                    p.afterAt = 0;
                else if (!p.afterAt)
                    p.afterAt = now + kStartedLateMs;   // our own player's does it in a moment
                else if (coop::IsDue(now, p.afterAt))
                {
                    p.afterAt = 0;
                    LOG_INFO("Gate: starting %08X, which a friend's game began", p.quest);
                    char line[32];
                    std::snprintf(line, sizeof(line), "startquest %08X", p.quest);
                    RunConsoleLine(line);
                }
            }
            if (!applies || open)
            {
                if (!applies)
                    p.hostAsksAt = 0;
                return false;
            }
            if (!p.hostAsksAt)
                p.hostAsksAt = now + kHostAsksMs;
            if (!coop::IsDue(now, p.hostAsksAt))
                return false;
            p.asked = false;
            return true;
        }
    }

    void UpdateGates(coop::Coop& coop, bool setting, bool down, uint32_t now)
    {
        if (!g_found)
            FindPlaces();
        g_down = down;
        bool host = coop.GetRole() == coop::Role::Host;
        if (host)
            coop.SetGatesOn(setting);
        const net::GateState s = coop.Gate();
        bool on = coop.InGame() && s.on && !coop.Remotes().empty() && s.gate < coop::kGateCount;
        if (!on)
        {
            for (std::atomic<uint32_t>& held : g_held)
                held = 0;
            for (std::atomic<bool>& guarded : g_guarded)
                guarded = false;
            CloseBox();
            g_known = false;
            return;
        }
        if (!g_known)   // what ended before we came, or before the load, isn't ours
            g_last = s;
        if (g_known && !(s == g_last) || !g_known && Open(s))
            Changed(coop, s, now);
        g_known = true;
        g_last = s;

        bool open = Open(s);
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
        {
            Place& p = g_places[i];
            if (p.releasedUntil && coop::IsDue(now, p.releasedUntil))
                p.releasedUntil = 0;
            if (KindOf(i) == Kind::Walk)
            {
                if (p.talkedAt && !p.asked && InDialogue())   // asked for when the talk is over
                    p.talkedAt = now;
                p.in = p.talkedAt && now - p.talkedAt < kTalkedMs;
            }
            bool applies = Applies(i), hold = !p.releasedUntil && applies;
            g_guarded[i] = p.ref && !p.releasedUntil;
            if (IsTalk(i))
            {
                if (TESObjectREFR* who = p.ref && InDialogue() ? DialoguePartner() : nullptr; who && RefId(who) == p.ref)
                    p.talkedAt = now;
                p.in = p.talkedAt && now - p.talkedAt < kTalkedMs;
                if (coop::kGates[i].waits && host && p.ref && HostAsks(i, hold, open, now))
                    p.in = true;
                p.asked = p.asked && applies;
                if (!hold)
                    p.heldAt = 0;
                else if (!p.heldAt || open)
                    p.heldAt = now;
                else if (!coop::kGates[i].waits && now - p.heldAt > kNobodyAsksMs)   // the one who talked left, or their game loaded
                    TakeBack(i);
            }
            if (KindOf(i) == Kind::Use)
                p.in = p.talkedAt && now - p.talkedAt < kUsedMs;
            if (g_held[i].exchange(hold ? p.ref : 0) != (hold ? p.ref : 0) && KindOf(i) != Kind::Use &&
                KindOf(i) != Kind::Walk)
                LOG_INFO("Gate: the script of %08X (%s) %s", p.ref, coop::kGates[i].what, hold ? "waits for everyone" :
                    "runs as in the game");
            if (!hold || !p.in || p.asked)
                continue;
            if (open)
            {
                p.asked = true;   // brought there, or came by while another asks
                continue;
            }
            coop::Pose me;
            // a use lasts a second only, and someone wedged on a doorstep can hang in their jump for good
            const bool inAir = IsJumping(Player());
            if (InMenu() || InLoadingScreen() || inAir && KindOf(i) != Kind::Use || !GetPose(Player(), me))
                continue;         // where they stand is where the others arrive
            p.asked = true;
            net::GateSay say;
            say.word = net::GateWord::Ask;
            say.gate = i;
            say.spot = {me.space, me.x, me.y, me.z, me.heading};
            LOG_INFO("Gate: asking to start %s at (%.0f, %.0f, %.0f)%s", coop::kGates[i].what, me.x, me.y, me.z,
                inAir ? ", in the air" : "");
            coop.SayAtGate(say);
        }
        if (!open)
            return;

        Where where = WhereAmI(s);
        if (coop::IsDue(now, g_nextSay))
        {
            g_nextSay = now + kSayEveryMs;
            net::GateSay say;
            say.gate = s.gate;
            say.ready = HowAmI(coop, s, down);
            say.where = where;
            coop.SayAtGate(say);
        }
        ShowBox(coop, s, now);
        // those far off come by the group's own way of following; those near step over
        if (s.phase == Phase::Bringing && where == Where::Near && s.by != coop.MyPlayerId() && !InMenu() &&
            coop::IsDue(now, g_nextStep))
        {
            g_nextStep = now + kStepEveryMs;
            coop::Pose to;
            to.space = s.spot.space;
            to.x = s.spot.x;
            to.y = s.spot.y;
            to.z = s.spot.z;
            to.heading = s.spot.heading;
            LOG_INFO("Gate: stepping over to the one who asked");
            TravelTo(to);
        }
    }

    void ForgetGates()
    {
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
        {
            g_places[i].in = g_places[i].asked = false;
            g_places[i].releasedUntil = g_places[i].talkedAt = g_places[i].heldAt = 0;
            g_places[i].hostAsksAt = g_places[i].afterAt = 0;
            g_held[i] = 0;
            g_guarded[i] = false;
        }
        CloseBox();
        g_known = g_answered = false;
    }

#ifdef NVCOOP_LAB
    std::string LabGateButton(int button)
    {
        if (!g_boxOpen)
            return "no box";
        g_labButton = button;
        return "pressed";
    }

    std::string LabGate(const coop::Coop& coop)
    {
        const net::GateState& s = coop.Gate();
        char line[256];
        std::snprintf(line, sizeof(line), "gate on=%d run=%d phase=%d why=%d by=%d who=%d box=%d", s.on, s.run,
            static_cast<int>(s.phase), static_cast<int>(s.why), s.by, s.who, g_boxOpen);
        std::string out = line;
        for (uint8_t i = 0; i < coop::kGateCount; ++i)
        {
            const Place& p = g_places[i];
            std::snprintf(line, sizeof(line), " | %d ref=%08X applies=%d held=%d in=%d asked=%d", i, p.ref, Applies(i),
                g_held[i].load() != 0, p.in, p.asked);
            out += line;
        }
        return out;
    }
#endif
}
