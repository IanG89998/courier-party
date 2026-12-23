// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"
#include "coop/locks.h"

#include <cstdint>
#include <map>
#include <vector>

class TESObjectREFR;

namespace game
{
    class Progress;
    class StandIns;

    class Doors
    {
    public:
        void Update(coop::Coop& coop, uint32_t now, Progress* progress, const StandIns& standIns);
        void Forget();

    private:
        void DecideLock(coop::Coop& coop, const net::LockAction& action, const StandIns& standIns);
        void OwnedLock(coop::Coop& coop, const net::LockAction& action, TESObjectREFR* ref, const StandIns& standIns);
        void Pickpocketed(coop::Coop& coop, const net::Pickpocket& m, const StandIns& standIns);
        void DecideUse(coop::Coop& coop, const coop::Coop::DoorUseFrom& use);
        void WatchLocks(coop::Coop& coop, Progress* progress, uint32_t now, bool host);
        coop::LockWatch m_watch;
        int m_watchTier = 0;
        std::map<uint8_t, int> m_caughtDay;   // the game day each friend was last caught stealing (locks, pockets)
        uint32_t m_usesRefused = 0, m_locksOpened = 0, m_locksRefused = 0, m_locksSent = 0;
        std::vector<uint32_t> m_refs;
        const void* m_cell = nullptr;
        uint32_t m_farSeen = 0;
        uint32_t m_nextList = 0, m_nextLook = 0;
        double m_lookMs = 0, m_listMs = 0;
        uint32_t m_looks = 0, m_lists = 0, m_applied = 0, m_nextLog = 0;
    };
}
