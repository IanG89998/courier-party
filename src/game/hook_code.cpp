// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/hook_code.h"

#include <windows.h>
#include <cstring>

namespace game
{
    namespace
    {
        // Every other thread of ours stands still while this lives. From the first one held to the last let go nothing
        // here may allocate, load a library or log: a held thread can own the lock that needs.
        class OthersHeld
        {
        public:
            OthersHeld()
            {
                static const auto next = reinterpret_cast<NextThreadFn>(
                    GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtGetNextThread"));
                if (!next)
                    return;
                const DWORD self = GetCurrentThreadId();
                // again until a round finds nobody new: one not held yet can have started another thread meanwhile
                for (int found = 1; found && m_count < kMost;)
                {
                    found = 0;
                    HANDLE thread = nullptr, after = nullptr;
                    while (m_count < kMost && next(GetCurrentProcess(), after, THREAD_SUSPEND_RESUME |
                        THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &thread) >= 0)
                    {
                        bool keep = false;
                        const DWORD id = GetThreadId(thread);
                        if (id && id != self && !Has(id) && SuspendThread(thread) != static_cast<DWORD>(-1))
                        {
                            m_held[m_count++] = {thread, id};
                            keep = true;
                            ++found;
                        }
                        if (after && !m_keepAfter)
                            CloseHandle(after);
                        after = thread;
                        m_keepAfter = keep;
                    }
                    if (after && !m_keepAfter)
                        CloseHandle(after);
                    m_keepAfter = false;
                }
            }

            ~OthersHeld()
            {
                for (int i = 0; i < m_count; ++i)
                {
                    ResumeThread(m_held[i].thread);
                    CloseHandle(m_held[i].thread);
                }
            }

            OthersHeld(const OthersHeld&) = delete;
            OthersHeld& operator=(const OthersHeld&) = delete;

            // one that stands at `from` itself hasn't begun, and gets the whole jump
            bool AnyInside(uintptr_t from, uintptr_t to) const
            {
                for (int i = 0; i < m_count; ++i)
                {
                    CONTEXT c;
                    c.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(m_held[i].thread, &c) && c.Eip > from && c.Eip < to)   // also waits till it is held
                        return true;
                }
                return false;
            }

        private:
            using NextThreadFn = LONG(NTAPI*)(HANDLE process, HANDLE after, ACCESS_MASK, ULONG, ULONG, HANDLE* next);
            static constexpr int kMost = 512;
            struct Thread { HANDLE thread; DWORD id; };

            bool Has(DWORD id) const
            {
                for (int i = 0; i < m_count; ++i)
                    if (m_held[i].id == id)
                        return true;
                return false;
            }

            Thread m_held[kMost];
            int m_count = 0;
            bool m_keepAfter = false;
        };

        constexpr DWORD kWaitMs = 1000;
    }

    std::mutex& HoldingThreads()
    {
        static std::mutex s_one;
        return s_one;
    }

    bool HookStartAt(uintptr_t function, const uint8_t* expect, size_t length, const void* to, uintptr_t* original)
    {
        auto* at = reinterpret_cast<uint8_t*>(function);
        if (length < 5 || length > 16 || std::memcmp(at, expect, length) != 0)
            return false;
        auto* back = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!back)
            return false;
        std::memcpy(back, at, length);
        back[length] = 0xE9;
        int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(at + length) -
            reinterpret_cast<uintptr_t>(back + length + 5));
        std::memcpy(back + length + 1, &rel, 4);
        FlushInstructionCache(GetCurrentProcess(), back, length + 5);
        DWORD old;
        if (!VirtualProtect(at, 8, PAGE_EXECUTE_READWRITE, &old))
        {
            VirtualFree(back, 0, MEM_RELEASE);
            return false;
        }
        *original = reinterpret_cast<uintptr_t>(back);
        // In one write: a thread that comes by finds the old start or the whole jump. What follows the jump stays as it
        // was, for a thread that is just past it.
        LONG64 code;
        std::memcpy(&code, at, 8);
        auto* bytes = reinterpret_cast<uint8_t*>(&code);
        bytes[0] = 0xE9;
        rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - reinterpret_cast<uintptr_t>(at + 5));
        std::memcpy(bytes + 1, &rel, 4);
        bool done = false;
        const DWORD began = GetTickCount();
        for (bool again = false; !done && GetTickCount() - began < kWaitMs; again = true)
        {
            if (again)
                Sleep(1);
            std::lock_guard<std::mutex> one(HoldingThreads());
            OthersHeld held;
            if (held.AnyInside(function, function + 5))
                continue;
            InterlockedExchange64(reinterpret_cast<volatile LONG64*>(at), code);
            done = true;
        }
        VirtualProtect(at, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, 8);
        return done;   // if not, `original` still is a good way to call it, and its memory stays
    }

    uintptr_t HookCallAt(uintptr_t site, const void* to, uintptr_t* original)
    {
        auto* at = reinterpret_cast<uint8_t*>(site);
        if (at[0] != 0xE8)
            return 0;
        int32_t rel;
        std::memcpy(&rel, at + 1, 4);
        uintptr_t was = site + 5 + rel;
        DWORD old;
        if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
            return 0;
        if (original)
            *original = was;
        rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (site + 5));
        InterlockedExchange(reinterpret_cast<volatile LONG*>(at + 1), rel);
        VirtualProtect(at, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, 5);
        return was;
    }
}
