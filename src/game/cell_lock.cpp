// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/cell_lock.h"

#ifdef NVCOOP_LAB
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"
#include "nvse/GameForms.h"

#include <atomic>
#include <cstring>
#include <unordered_map>

// The game locks a cell while it goes through what is in it. A cell that stays locked stops the game for good: the next
// thread that looks through it waits for ever, and the main thread waits for that one. Here each cell's last takings
// and lettings go are kept, on every thread, with the calls that led to them; a freeze prints those of the locked cells.
namespace game
{
    namespace
    {
        using LockFn = void(__thiscall*)(void* lock, const char* name);
        using UnlockFn = void(__thiscall*)(void* lock);
        LockFn g_takeLock = nullptr;
        UnlockFn g_letGo = nullptr;
        constexpr uintptr_t kLockInCell = layout::kCellLock;
        constexpr int kKept = 48;

        struct Step
        {
            uint32_t at;
            DWORD thread;
            uint32_t ownerBefore, countBefore, ownerAfter, countAfter;
            void* from[7];
            uint8_t depth;
            bool take;
        };
        struct History
        {
            Step steps[kKept];
            uint32_t n = 0;
        };
        SRWLOCK g_guard = SRWLOCK_INIT;
        std::unordered_map<void*, History> g_cells;   // by the lock's address
        std::atomic<uint32_t> g_taken{0}, g_released{0}, g_strangers{0};

        void Note(void* lock, bool take, bool newCell, uint32_t ownerBefore, uint32_t countBefore, uint32_t ownerAfter,
            uint32_t countAfter)
        {
            AcquireSRWLockShared(&g_guard);
            const bool known = g_cells.count(lock) != 0;
            ReleaseSRWLockShared(&g_guard);
            if (!known && !newCell)
                return;
            Step s{GetTickCount(), GetCurrentThreadId(), ownerBefore, countBefore, ownerAfter, countAfter};
            s.take = take;
            s.depth = static_cast<uint8_t>(CaptureStackBackTrace(2, 7, s.from, nullptr));
            ++(take ? g_taken : g_released);
            if (!take && ownerBefore != s.thread)
                ++g_strangers;
            AcquireSRWLockExclusive(&g_guard);
            History& h = g_cells[lock];
            h.steps[h.n++ % kKept] = s;
            ReleaseSRWLockExclusive(&g_guard);
        }

        __declspec(noinline) void __fastcall Lock(void* lock, void*, const char* name)
        {
            const auto* word = static_cast<const volatile uint32_t*>(lock);
            const uint32_t owner = word[0], count = word[1];
            g_takeLock(lock, name);
            Note(lock, true, name == reinterpret_cast<const char*>(addr::kCellRefLockName), owner, count, word[0], word[1]);
        }

        __declspec(noinline) void __fastcall Unlock(void* lock)
        {
            const auto* word = static_cast<const volatile uint32_t*>(lock);
            const uint32_t owner = word[0], count = word[1];
            // noted first: once let go, another thread's taking could come before this one in the list
            Note(lock, false, false, owner, count, count == 1 ? 0 : owner, count - 1);
            g_letGo(lock);
        }

        std::string Calls(void* const* from, int depth)
        {
            std::string all;
            for (int i = 0; i < depth; ++i)
            {
                char one[96], file[MAX_PATH] = "?";
                HMODULE module = nullptr;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(from[i]), &module))
                    GetModuleFileNameA(module, file, MAX_PATH);
                const char* name = std::strrchr(file, '\\');
                name = name ? name + 1 : file;
                std::snprintf(one, sizeof(one), "%s%.40s+%X", i ? " < " : "", _stricmp(name, "FalloutNV.exe") ? name : "",
                    static_cast<unsigned>(reinterpret_cast<uintptr_t>(from[i]) - reinterpret_cast<uintptr_t>(module)));
                all += one;
            }
            return all;
        }

        // a cell whose lock isn't free: taken, or let go more often than taken
        bool Odd(const void* lock, uint32_t& owner, uint32_t& count, uint32_t& id)
        {
            __try
            {
                const auto* word = static_cast<const uint32_t*>(lock);
                const auto* cell = static_cast<const char*>(lock) - kLockInCell;
                owner = word[0];
                count = word[1];
                id = reinterpret_cast<const TESForm*>(cell)->refID;
                return *reinterpret_cast<const uint32_t*>(cell) == addr::kCellVtable && (owner || count);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;   // a cell that is gone
            }
        }
    }

    void WatchCellLocks()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kLockStart[] = {0x53, 0x8B, 0xDC, 0x51, 0x83, 0xE4, 0xE0};
        static const uint8_t kUnlockStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};
        HookStart(addr::kSpinLockUnlock, kUnlockStart, sizeof(kUnlockStart),
            reinterpret_cast<const void*>(&Unlock), g_letGo);
        if (g_letGo)
            HookStart(addr::kSpinLockLock, kLockStart, sizeof(kLockStart),
                reinterpret_cast<const void*>(&Lock), g_takeLock);
        LOG_INFO("Cell locks: %s", g_takeLock ? "watched" : "the game's code isn't as expected; not watched");
    }

    void LabCellLocksFrozen()
    {
        LOG_WARN("%s", LabCellLocks().c_str());
        int cells = 0;
        AcquireSRWLockShared(&g_guard);
        for (const auto& [lock, h] : g_cells)
        {
            uint32_t owner = 0, count = 0, id = 0;
            if (!Odd(lock, owner, count, id) || ++cells > 8)
                continue;
            LOG_WARN("Cell locks: %08X at %p is held by thread %u (main %u), %d times; its last steps:", id, lock, owner,
                g_mainThread, static_cast<int>(count));
            for (uint32_t i = h.n > kKept ? h.n - kKept : 0; i < h.n; ++i)
            {
                const Step& s = h.steps[i % kKept];
                if (i && h.n - i < kKept)
                {
                    const Step& was = h.steps[(i - 1) % kKept];
                    if (was.countAfter != s.countBefore || (was.ownerAfter != s.ownerBefore && s.ownerBefore))
                        LOG_WARN("Cell locks:   CHANGED by something else: %u %u was, %u %u is", was.ownerAfter,
                            was.countAfter, s.ownerBefore, s.countBefore);
                }
                LOG_WARN("Cell locks:   %u ms ago, thread %u %s: owner %u count %u, then %u %u: %s", GetTickCount() - s.at,
                    s.thread, s.take ? "took it" : "let it go", s.ownerBefore, s.countBefore, s.ownerAfter, s.countAfter,
                    Calls(s.from, s.depth).c_str());
            }
        }
        ReleaseSRWLockShared(&g_guard);
    }

    std::string LabCellLocks()
    {
        std::string odd;
        int cells = 0;
        AcquireSRWLockShared(&g_guard);
        for (const auto& [lock, h] : g_cells)
        {
            uint32_t owner = 0, count = 0, id = 0;
            if (!Odd(lock, owner, count, id))
                continue;
            char one[64];
            std::snprintf(one, sizeof(one), " %08X(owner %u, %d)", id, owner, static_cast<int>(count));
            if (++cells <= 8)
                odd += one;
        }
        ReleaseSRWLockShared(&g_guard);
        return "Cell locks: odd=" + std::to_string(cells) + " taken=" + std::to_string(g_taken.load()) + " letgo=" +
            std::to_string(g_released.load()) + " bystrangers=" + std::to_string(g_strangers.load()) + odd;
    }
}
#endif
