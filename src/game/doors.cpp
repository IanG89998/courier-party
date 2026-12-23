// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/doors.h"
#include "game/far_interior.h"
#include "game/second_world.h"

#include "coop/clock.h"
#include "coop/locks.h"
#include "game/game.h"
#include "game/locks.h"
#include "game/pickpocket.h"
#include "game/progress.h"
#include "game/standins.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>

#include <cmath>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 250;
        constexpr uint32_t kListMs = 2000;
        constexpr float kMyReach = 400;

        double MsSince(const LARGE_INTEGER& start)
        {
            LARGE_INTEGER end, freq;
            QueryPerformanceCounter(&end);
            QueryPerformanceFrequency(&freq);
            return 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
        }

        bool IsOpen(int openState)
        {
            return openState == 1 || openState == 2;
        }

        bool Apply(const net::DoorState& want)
        {
            TESObjectREFR* ref = LookupRef(want.ref);
            DoorInfo now = ReadDoor(ref);
            if (now.open == 0)
                return false;
            bool open = (want.flags & net::kDoorOpen) != 0, locked = (want.flags & net::kDoorLocked) != 0;
            if (!now.leadsAway && IsOpen(now.open) != open)
                SetDoorOpen(ref, open);
            if (now.locked != locked || (locked && now.lockLevel != want.lockLevel))
                SetDoorLocked(ref, locked, want.lockLevel);
            const TESObjectREFR* player = Player();
            float away = player ? std::sqrt((ref->posX - player->posX) * (ref->posX - player->posX) +
                (ref->posY - player->posY) * (ref->posY - player->posY) + (ref->posZ - player->posZ) *
                (ref->posZ - player->posZ)) : -1;
            LOG_DEBUG("Door %08X set %s, %s (as the host's; we are %.0f units from it)", want.ref, open ? "open" :
                "closed", locked ? "locked" : "unlocked", away);
            return true;
        }

        bool Near(coop::Coop& coop, uint8_t player, TESObjectREFR* ref)
        {
            coop::Pose them, it;
            return coop.PlayerPose(player, them) && GetPose(ref, it) &&
                coop::Within(them, it, coop::kLockReach + coop::kLockReachSlack);
        }

        const char* HowText(net::LockHow how)
        {
            return how == net::LockHow::Hacked ? "hacked" : how == net::LockHow::Key ? "opened with its key" : "picked";
        }
    }

    // The host's game decides locks: a friend's pick, hack or key opens the lock here only if it is locked here, of
    // a kind that opens that way, and the friend is at it. The XP is paid here, from the game's own table, as its own
    // lockpicking and hacking screens pay it. The friend's game then shows our lock (door states).
    void Doors::DecideLock(coop::Coop& coop, const net::LockAction& action, const StandIns& standIns)
    {
        std::string who = coop.NameOf(action.player);
        TESObjectREFR* ref = LookupRef(action.ref);
        coop::LockFacts f;
        f.here = IsLockableRef(ref);
        if (f.here)
        {
            f.terminal = IsTerminalRef(ref);
            f.nearby = Near(coop, action.player, ref);
            f.locked = GameSaysLocked(ref);
            f.tier = LockTier(ref);
            f.hasKey = LockNamesKey(ref);
        }
        coop::LockVerdict verdict = coop::DecideLock(f, action.how);
        if (verdict != coop::LockVerdict::Open)
        {
            ++m_locksRefused;
            LOG_INFO("Locks: %s %s %08X in their game: %s; stays as it is here", who.c_str(), HowText(action.how),
                action.ref, coop::LockVerdictText(verdict));
            return;
        }
        int32_t xp = action.how == net::LockHow::Picked && !TakeFirstPick(ref) ? 0 : LockXp(action.how, f.tier);
        SetDoorLocked(ref, false, 0);
        GiveXp(xp);
        ++m_locksOpened;
        LOG_INFO("Locks: %s %s %08X (tier %d): opened here, %d XP paid here", who.c_str(), HowText(action.how),
            action.ref, f.tier, xp);
        OwnedLock(coop, action, ref, standIns);
    }

    // An owned lock: what the game's lockpicking and hacking screens do when its own player opens one, done here for
    // the friend. Karma is the party's (ours, which the friends show); the owner's people who see the friend's
    // character mark the crime and, caught twice in a game day, attack it.
    void Doors::OwnedLock(coop::Coop& coop, const net::LockAction& action, TESObjectREFR* ref,
        const StandIns& standIns)
    {
        TESForm* owner = LockOwner(ref);
        if (!owner || action.how == net::LockHow::Key)
            return;
        TESObjectREFR* thief = standIns.Character(action.player);
        int looked = 0, theirs = 0;
        std::vector<TESObjectREFR*> witnesses = OwnerWitnesses(owner, thief, &looked, &theirs);
        int today = GameDaysPassed();
        auto caught = m_caughtDay.find(action.player);
        coop::OwnedLockFacts f;
        f.owned = true;
        f.ownerEvil = OwnerIsEvil(owner);
        f.stealingKarma = StealingKarma();
        f.seen = !witnesses.empty();
        f.caughtToday = caught != m_caughtDay.end() && caught->second == today;
        coop::OwnedLockOutcome out = coop::DecideOwnedLock(f, action.how);
        if (out.karma)
            GiveKarma(out.karma);
        if (out.crime)
        {
            MarkMinorCrime(witnesses.front());
            m_caughtDay[action.player] = today;
        }
        if (out.attack)
            for (TESObjectREFR* w : witnesses)
                AttackFor(w, thief);
        if (f.seen)
            LOG_INFO("Locks: %08X is owned by %08X (%s): %d karma; %u of theirs saw %s, first %08X: %s", action.ref,
                owner->refID, f.ownerEvil ? "evil" : "not evil", out.karma, static_cast<unsigned>(witnesses.size()),
                coop.NameOf(action.player).c_str(), RefId(witnesses.front()),
                out.attack ? "caught again today, they attack" : "a crime marked");
        else
            LOG_INFO("Locks: %08X is owned by %08X (%s): %d karma; no one of theirs saw %s (%d of theirs among %d near "
                "us%s)", action.ref, owner->refID, f.ownerEvil ? "evil" : "not evil", out.karma,
                coop.NameOf(action.player).c_str(), theirs, looked, thief ? "" : "; their character isn't here");
    }

    void Doors::Pickpocketed(coop::Coop& coop, const net::Pickpocket& m, const StandIns& standIns)
    {
        constexpr float kReach = 1000;   // as far as the two games may disagree on where they stand
        TESObjectREFR* victim = LookupRef(m.ref);
        TESObjectREFR* thief = standIns.Character(m.player);
        coop::Pose at, from;
        std::string who = coop.NameOf(m.player);
        if (!victim || !IsActor(victim) || victim == Player() || standIns.IsStandIn(victim) || IsDead(victim) ||
            IsTeammate(victim) || KnockedOut(victim) || !GetPose(victim, at) || !GetPose(thief, from) ||
            at.space != from.space || std::hypot(at.x - from.x, at.y - from.y, at.z - from.z) > kReach)
        {
            LOG_INFO("Pickpocket: %s tried %08X's pocket in their game; nobody to react here", who.c_str(), m.ref);
            if (m.planted)
                coop.RefundItems(m.player, {m.planted, 1});
            return;
        }
        if (m.planted)
        {
            bool done = PlantExplosive(thief, victim, m.planted);
            if (!done)
                coop.RefundItems(m.player, {m.planted, 1});
            LOG_INFO("Pickpocket: %s planted %08X live on %s (%08X)%s", who.c_str(), m.planted, Name(victim), m.ref,
                done ? "" : ": not possible here, given back");
            return;
        }
        int today = GameDaysPassed();
        auto last = m_caughtDay.find(m.player);
        coop::PickpocketFacts f;
        f.victimEvil = OwnerIsEvil(victim->baseForm);
        f.stealingKarma = StealingKarma();
        f.caught = m.caught;
        f.caughtToday = last != m_caughtDay.end() && last->second == today;
        coop::PickpocketOutcome out = coop::DecidePickpocket(f);
        if (out.karma)
            GiveKarma(out.karma);
        if (out.crime)
        {
            MarkMinorCrime(victim);
            m_caughtDay[m.player] = today;
        }
        if (out.warn)
            WarnThief(victim, thief);
        if (out.attack)
            AttackThief(victim, thief);
        LOG_INFO("Pickpocket: %s tried %s's (%08X) pocket: %d karma; %s", who.c_str(), Name(victim), m.ref, out.karma,
            !out.crime ? "unnoticed" : out.warn ? "caught, a crime marked and a warning" :
            "caught again today, they attack");
    }

    // A friend's door use: only opening and closing is theirs, at the door, and only while it is unlocked here
    void Doors::DecideUse(coop::Coop& coop, const coop::Coop::DoorUseFrom& use)
    {
        TESObjectREFR* ref = LookupRef(use.door.ref);
        DoorInfo now = ReadDoor(ref);
        coop::DoorUseFacts f;
        f.here = now.open != 0;
        if (f.here)
        {
            f.nearby = Near(coop, use.playerId, ref);
            f.openHere = IsOpen(now.open);
            f.lockedHere = now.locked;
        }
        f.wantOpen = (use.door.flags & net::kDoorOpen) != 0;
        f.wantLocked = (use.door.flags & net::kDoorLocked) != 0;
        coop::DoorUseDecision d = coop::DecideDoorUse(f);
        if (d.verdict == coop::DoorUseVerdict::Apply)
        {
            SetDoorOpen(ref, f.wantOpen);
            ++m_applied;
            LOG_DEBUG("Door %08X %s for %s", use.door.ref, f.wantOpen ? "opened" : "closed",
                coop.NameOf(use.playerId).c_str());
        }
        else if (d.verdict == coop::DoorUseVerdict::Refused)
        {
            ++m_usesRefused;
            LOG_INFO("Doors: %s's use of %08X (%s, %s) not done here: %s", coop.NameOf(use.playerId).c_str(),
                use.door.ref, f.wantOpen ? "open" : "closed", f.wantLocked ? "locked" : "unlocked", d.why);
        }
    }

    // Our own player's picks, hacks and keys, as our game shows them. A friend tells the host, whose game decides;
    // the XP our game paid for it is the host's to pay, so it isn't told to the host as XP of our own (Progress)
    void Doors::WatchLocks(coop::Coop& coop, Progress* progress, uint32_t now, bool host)
    {
        LockUse use;
        if (TakeLockUse(use))
        {
            m_watch.Used(use.ref, use.terminal, use.hasKey, now);
            m_watchTier = use.tier;
        }
        if (!m_watch.Watching())
            return;
        TESObjectREFR* ref = LookupRef(m_watch.Ref());
        bool screen = MenuOpen(m_watch.Terminal() ? kHackingMenu : kLockpickMenu);
#ifdef NVCOOP_LAB
        screen = screen || LabScreenUp();
#endif
        net::LockAction action;
        if (!m_watch.Look(now, screen, ref && GameSaysLocked(ref) == 0, action) || host)
            return;
        int32_t xp = LockXp(action.how, m_watchTier);
        if (progress && xp > 0)
            progress->Expect(xp, 0);
        coop.SendLockAction(action);
        ++m_locksSent;
        LOG_INFO("Locks: we %s %08X (tier %d); told the host, whose game decides (our %d XP for it is the host's to "
            "pay)", HowText(action.how), action.ref, m_watchTier, xp);
    }

    void Doors::Forget()
    {
        m_watch.Forget();
        m_refs.clear();
        m_cell = nullptr;
        m_nextList = 0;
    }

    void Doors::Update(coop::Coop& coop, uint32_t now, Progress* progress, const StandIns& standIns)
    {
        if (!coop.InGame())
        {
            Forget();
            return;
        }
        bool host = coop.GetRole() == coop::Role::Host;
        WatchLocks(coop, progress, now, host);
        if (host)
        {
            // a pick or key opens the lock here before the door use that opens the door is looked at
            for (const net::LockAction& action : coop.TakeLockActions())
                DecideLock(coop, action, standIns);
            for (const net::Pickpocket& m : coop.TakePickpockets())
                Pickpocketed(coop, m, standIns);
            for (const coop::Coop::DoorUseFrom& use : coop.TakeDoorUses())
                DecideUse(coop, use);
        }

        if (!coop::IsDue(now, m_nextLook))
            return;
        m_nextLook = now + kLookMs;
        TESObjectREFR* player = Player();
        if (!player || !player->parentCell)
            return;

        if (player->parentCell != m_cell || coop::IsDue(now, m_nextList) || (host && FarInteriorsChanged() + SecondWorldChanged() != m_farSeen))
        {
            LARGE_INTEGER start;
            QueryPerformanceCounter(&start);
            std::vector<TESObjectREFR*> doors, boxes, terminals;
            DoorsNear(doors, LoadedReach(), host);
            ContainersNear(boxes, LoadedReach(), host);
            TerminalsNear(terminals, LoadedReach(), host);
            m_farSeen = FarInteriorsChanged() + SecondWorldChanged();
            m_refs.clear();
            for (TESObjectREFR* d : doors)
                m_refs.push_back(RefId(d));
            for (TESObjectREFR* b : boxes)
                if (ReadDoor(b).open)
                    m_refs.push_back(RefId(b));
            for (TESObjectREFR* t : terminals)
                m_refs.push_back(RefId(t));
            m_cell = player->parentCell;
            m_nextList = now + kListMs;
            m_listMs += MsSince(start);
            ++m_lists;
        }

        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        std::vector<coop::LocalDoor> local;
        local.reserve(m_refs.size());
        for (uint32_t id : m_refs)
        {
            TESObjectREFR* ref = LookupRef(id);
            DoorInfo info = ReadDoor(ref);
            if (info.open == 0 || !net::IsDoorRef(id))
                continue;
            coop::LocalDoor d;
            d.state = coop::SharedDoor(id, IsOpen(info.open), info.leadsAway, info.locked,
                static_cast<uint8_t>(info.lockLevel));
            float dx = ref->posX - player->posX, dy = ref->posY - player->posY, dz = ref->posZ - player->posZ;
            d.nearMe = dx * dx + dy * dy + dz * dz < kMyReach * kMyReach;
            local.push_back(d);
        }
        if (host)
        {
            std::vector<net::DoorState> states;
            states.reserve(local.size());
            for (const coop::LocalDoor& d : local)
                states.push_back(d.state);
            coop.SetDoors(std::move(states));
        }
        else
            for (const net::DoorState& fix : coop.ObserveDoors(now, local))
                if (Apply(fix))
                    ++m_applied;
        m_lookMs += MsSince(start);
        ++m_looks;

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && m_looks)
                LOG_INFO("Doors: %u near; reading them took %.3f ms on average (%u times), listing %.3f ms (%u "
                    "times); %u changed to match %s; %u friends' uses refused; locks: %u opened for friends, %u "
                    "refused, %u of ours told the host", static_cast<unsigned>(local.size()), m_lookMs / m_looks,
                    m_looks, m_lists ? m_listMs / m_lists : 0.0, m_lists, m_applied,
                    host ? "friends' uses" : "the host", m_usesRefused, m_locksOpened, m_locksRefused, m_locksSent);
            m_nextLog = now + 60000;
            m_lookMs = m_listMs = 0;
            m_looks = m_lists = m_applied = m_usesRefused = m_locksOpened = m_locksRefused = m_locksSent = 0;
        }
    }
}
