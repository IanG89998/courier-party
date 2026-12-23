// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <atomic>
#include <cstdint>

#include <windows.h>

namespace game
{
    // Things of the game that one thread works on at a time. Another thread that wants the same one waits, but never
    // longer than the table's limit: then it goes on as the game would, so two threads can't stop each other for good.
    // A thread that already holds a thing may ask for it again.
    class Claims
    {
    public:
        explicit constexpr Claims(DWORD longestWait) : m_longest(longestWait) {}
        std::atomic<uint32_t> waited{0}, gaveUp{0};

        class Hold
        {
        public:
            Hold(Claims& claims, void* thing) : m_claims(claims)
            {
                if (thing)
                    m_claim = claims.Take(thing, m_waited);
            }
            ~Hold()
            {
                if (m_claim)
                    m_claims.Release(m_claim);
            }
            bool Waited() const { return m_waited; }
            Hold(const Hold&) = delete;
            Hold& operator=(const Hold&) = delete;
        private:
            Claims& m_claims;
            void* m_claim = nullptr;
            bool m_waited = false;
        };

    private:
        struct Claim { void* thing; DWORD thread; };

        void* Take(void* thing, bool& hadToWait)   // null: already this thread's, no room, or waited too long
        {
            const DWORD me = GetCurrentThreadId();
            ULONGLONG since = 0;
            Claim* claim = nullptr;
            AcquireSRWLockExclusive(&m_lock);
            for (;;)
            {
                Claim* free = nullptr;
                bool taken = false, mine = false;
                for (Claim& c : m_table)
                    if (!c.thing)
                        free = free ? free : &c;
                    else if (c.thing == thing)
                        (c.thread == me ? mine : taken) = true;
                if (!taken)
                {
                    if (!mine && free)
                        *(claim = free) = {thing, me};
                    break;
                }
                const ULONGLONG now = GetTickCount64();
                if (!since)
                {
                    since = now;
                    hadToWait = true;
                    ++waited;
                }
                if (now - since >= m_longest)
                {
                    ++gaveUp;
                    break;
                }
                SleepConditionVariableSRW(&m_released, &m_lock, static_cast<DWORD>(m_longest - (now - since)), 0);
            }
            ReleaseSRWLockExclusive(&m_lock);
            return claim;
        }

        void Release(void* claim)
        {
            AcquireSRWLockExclusive(&m_lock);
            static_cast<Claim*>(claim)->thing = nullptr;
            ReleaseSRWLockExclusive(&m_lock);
            WakeAllConditionVariable(&m_released);
        }

        const DWORD m_longest;   // ms
        Claim m_table[16]{};     // a few at a time
        SRWLOCK m_lock = SRWLOCK_INIT;
        CONDITION_VARIABLE m_released = CONDITION_VARIABLE_INIT;
    };
}
