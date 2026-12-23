// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>

namespace coop
{
    // Doors, locks and terminals: the host's game decides. A friend's game sends what its player did (opened or
    // closed a door, picked a lock, hacked a terminal, used a key) and the host's game checks it against its own
    // state, opens the lock there and pays the XP; the friend's game then shows the host's state.

    constexpr float kLockReach = 400;   // how near a player must be to what it opens (the friend's own reach)
    constexpr float kLockReachSlack = 300;   // the host sees the friend's character a little late
    constexpr uint32_t kLockWatchMs = 2000;   // a use with no lock screen opens it at once (a key) or not at all

    // GetLocked: 0 unlocked, 1 locked, 2 opens only with its key (a door or box); a locked terminal says 2
    struct LockFacts
    {
        bool here = false;   // the reference is in the host's game
        bool terminal = false;
        bool nearby = false;   // the friend's character is near it in the host's game
        int locked = 0;
        int tier = 0;   // 0 very easy to 4 very hard, 5 needs its key
        bool hasKey = false;   // the lock names a key
    };
    enum class LockVerdict
    {
        Open,
        NotHere,
        TooFar,
        NotLocked,
        NeedsKey,
        WrongKind,
    };
    inline LockVerdict DecideLock(const LockFacts& f, net::LockHow how)
    {
        if (!f.here)
            return LockVerdict::NotHere;
        if ((how == net::LockHow::Hacked) != f.terminal)
            return LockVerdict::WrongKind;
        if (!f.nearby)
            return LockVerdict::TooFar;
        if (f.locked == 0)
            return LockVerdict::NotLocked;
        if (how == net::LockHow::Key)
            return f.hasKey ? LockVerdict::Open : LockVerdict::NeedsKey;
        return (!f.terminal && f.locked == 2) || f.tier > 4 ? LockVerdict::NeedsKey : LockVerdict::Open;
    }
    inline const char* LockVerdictText(LockVerdict v)
    {
        switch (v)
        {
        case LockVerdict::Open: return "opened";
        case LockVerdict::NotHere: return "not here";
        case LockVerdict::TooFar: return "they aren't near it here";
        case LockVerdict::NotLocked: return "not locked here";
        case LockVerdict::NeedsKey: return "it opens only with its key here";
        case LockVerdict::WrongKind: return "not that kind of lock here";
        }
        return "?";
    }

    // An owned lock a friend's pick or hack opened in the host's game: what the game's own screens do when its player
    // opens one (LockPickMenu, HackingMenu), done for the friend by the host's game. Karma and crimes are the party's,
    // kept in the host's game; the owner's people react to the friend's character, who did it.
    struct OwnedLockFacts
    {
        bool owned = false;
        bool ownerEvil = false;   // an evil faction, or an owner whose karma is evil or very evil
        int stealingKarma = 0;   // fKarmaModStealing
        bool seen = false;   // one of the owner's people here detects the friend's character
        bool caughtToday = false;   // that friend was already caught at an owned lock this game day
    };
    struct OwnedLockOutcome
    {
        int32_t karma = 0;   // given to the party (the host's player)
        bool crime = false;   // the witness's factions mark a minor crime (Actor::AddFactionMinorCrime)
        bool attack = false;   // the witnesses attack the friend's character
    };
    // The lockpicking screen costs karma for an owned lock whose owner isn't evil, seen or not; the hacking screen
    // costs none. Either is a crime when one of the owner's people sees it. The game's theft alarm warns the first
    // time and attacks when the same thief is caught again that game day (Actor::StealAlarm, bAttackOnNextTheft).
    inline OwnedLockOutcome DecideOwnedLock(const OwnedLockFacts& f, net::LockHow how)
    {
        OwnedLockOutcome out;
        if (!f.owned || how == net::LockHow::Key)
            return out;
        if (how == net::LockHow::Picked && !f.ownerEvil)
            out.karma = f.stealingKarma;
        out.crime = f.seen;
        out.attack = f.seen && f.caughtToday;
        return out;
    }

    // A friend's try at an NPC's pocket, as the game reckons its own player's (ContainerMenu::PickpocketCheck,
    // Actor::PickpocketAlarm): karma for each try unless the victim is evil; when caught, a crime, and an attack the
    // second time that game day. Theft and pockets share that count.
    struct PickpocketFacts
    {
        bool victimEvil = false;
        int stealingKarma = 0;
        bool caught = false;
        bool caughtToday = false;
    };
    struct PickpocketOutcome
    {
        int32_t karma = 0;
        bool crime = false, warn = false, attack = false;
    };
    inline PickpocketOutcome DecidePickpocket(const PickpocketFacts& f)
    {
        PickpocketOutcome out;
        out.karma = f.victimEvil ? 0 : f.stealingKarma;
        out.crime = f.caught;
        out.attack = f.caught && f.caughtToday;
        out.warn = f.caught && !f.caughtToday;
        return out;
    }

    // A friend's door use, against the host's door: only opening and closing is a player's to do. Locking and
    // unlocking come only from the host's own game, or a LockAction it accepted.
    struct DoorUseFacts
    {
        bool here = false;
        bool nearby = false;
        bool openHere = false, lockedHere = false;
        bool wantOpen = false, wantLocked = false;
    };
    enum class DoorUseVerdict
    {
        Apply,   // open or close it here
        Nothing,   // already as wanted
        Refused,
    };
    struct DoorUseDecision
    {
        DoorUseVerdict verdict = DoorUseVerdict::Refused;
        const char* why = "";
    };
    inline DoorUseDecision DecideDoorUse(const DoorUseFacts& f)
    {
        if (!f.here)
            return {DoorUseVerdict::Refused, "not a door here"};
        if (!f.nearby)
            return {DoorUseVerdict::Refused, "they aren't near it here"};
        if (f.wantLocked != f.lockedHere)
            return {DoorUseVerdict::Refused, f.wantLocked ? "they locked it; only our game locks doors" :
                "they unlocked it with no pick or key we accepted"};
        if (f.wantOpen == f.openHere)
            return {DoorUseVerdict::Nothing, "already so here"};
        if (f.lockedHere)
            return {DoorUseVerdict::Refused, "locked here"};
        return {DoorUseVerdict::Apply, ""};
    }

    // The friend's side: what its own player did to a lock. A use of something locked starts watching it; it opening
    // while the lockpicking or hacking screen is up is a pick or a hack, it opening at once after the use is a key.
    class LockWatch
    {
    public:
        void Used(uint32_t ref, bool terminal, bool hasKey, uint32_t now)
        {
            m_ref = ref;
            m_terminal = terminal;
            m_hasKey = hasKey;
            m_since = now;
            m_screen = false;
        }
        bool Watching() const { return m_ref != 0; }
        uint32_t Ref() const { return m_ref; }
        bool Terminal() const { return m_terminal; }
        // screenUp: the lockpicking screen (a door or box) or the hacking screen (a terminal) is open
        bool Look(uint32_t now, bool screenUp, bool unlocked, net::LockAction& out)
        {
            if (!m_ref)
                return false;
            if (screenUp)
                m_screen = true;
            if (unlocked)
            {
                out = net::LockAction{};
                out.ref = m_ref;
                out.how = m_screen ? (m_terminal ? net::LockHow::Hacked : net::LockHow::Picked) : net::LockHow::Key;
                bool known = m_screen || (m_hasKey && !m_terminal);
                m_ref = 0;
                return known;
            }
            if (!screenUp && now - m_since >= kLockWatchMs)
                m_ref = 0;
            return false;
        }
        void Forget() { m_ref = 0; }

    private:
        uint32_t m_ref = 0, m_since = 0;
        bool m_terminal = false, m_hasKey = false, m_screen = false;
    };

    // A quest command from a friend's script, against the host's game: the script must be one of the game's that
    // names the quest, run by something near the friend (when it ran on a placed reference), and the stage or
    // objective must be the quest's own.
    struct QuestCommandCheck
    {
        bool scriptHere = false;   // a script of the game's data, not the console or a plugin's
        bool scriptNamesQuest = false;
        bool placedSource = false;   // it ran on a reference placed in the world (not the player or an item)
        bool sourceHere = false, sourceRunsScript = false, nearby = false;
        bool partOfQuest = false;   // the stage or objective is the quest's own
        bool hostNpcs = false;      // it ran on an NPC the host's game runs, outside OnActivate
    };
    inline const char* RefuseQuestCommand(const QuestCommandCheck& c)
    {
        if (!c.scriptHere)
            return "not from a script of the game's";
        if (!c.scriptNamesQuest)
            return "that script doesn't name the quest";
        if (c.placedSource && !c.sourceHere)
            return "what ran it isn't here";
        if (c.placedSource && !c.sourceRunsScript)
            return "what ran it doesn't carry that script here";
        if (c.placedSource && !c.nearby)
            return "they aren't near what ran it";
        if (c.hostNpcs)
            return "it ran on an NPC our game runs; our own copy of its script decides";
        if (!c.partOfQuest)
            return "no such stage or objective in the quest";
        return nullptr;
    }
}
