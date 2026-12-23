// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace game
{
    // A lock nobody waits for longer than a set time, for use around the game's code, which takes locks of its own: whoever
    // waited that long goes on without it, as the game does by itself. So it can't be part of a wait that never ends. The
    // same thread may take it again. Once somebody gave up on a holder, nobody waits for that same hold again: many changes
    // in a row by a thread the holder waits for would otherwise each wait the whole time.
    class BoundedTurn
    {
    public:
        explicit BoundedTurn(DWORD most) : most_(most), mutex_(CreateMutexW(nullptr, FALSE, nullptr)) {}
        ~BoundedTurn() { if (mutex_) CloseHandle(mutex_); }
        BoundedTurn(const BoundedTurn&) = delete;
        BoundedTurn& operator=(const BoundedTurn&) = delete;

        // True: it is this thread's until Give(). False: go on without it, and don't call Give().
        bool Take()
        {
            if (!mutex_)
                return false;
            uint32_t hold = hold_;
#ifdef NVCOOP_LAB
            ++taken_;
            DWORD got = WaitForSingleObject(mutex_, 0);
            if (got == WAIT_TIMEOUT)
            {
                ++waited_;
                if (hold != gaveUpOn_)
                    got = WaitForSingleObject(mutex_, most_);
            }
#else
            DWORD got = WaitForSingleObject(mutex_, hold == gaveUpOn_ ? 0 : most_);
#endif
            if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED)
            {
                if (got == WAIT_ABANDONED)   // its holder ended without Give()
                    depth_ = 0;
                if (depth_++ == 0)
                    ++hold_;
                return true;
            }
            gaveUpOn_ = hold;
            ++gaveUp_;
            return false;
        }

        void Give()
        {
            --depth_;
            ReleaseMutex(mutex_);
        }

        uint32_t GaveUp() const { return gaveUp_; }
#ifdef NVCOOP_LAB
        uint32_t Taken() const { return taken_; }     // how often it was asked for
        uint32_t Waited() const { return waited_; }   // and another thread had it just then, given up or not
#endif

    private:
        const DWORD most_;
        const HANDLE mutex_;
        uint32_t depth_ = 0;                        // the holder's only
        std::atomic<uint32_t> hold_{1}, gaveUpOn_{0};   // which hold it is, from 1 on
        std::atomic<uint32_t> gaveUp_{0};
#ifdef NVCOOP_LAB
        std::atomic<uint32_t> taken_{0}, waited_{0};
#endif
    };
}
