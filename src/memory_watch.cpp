// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "memory_watch.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace
{
    std::atomic<uint32_t> g_free{0}, g_largest{0}, g_reserved{0}, g_looks{0};

    DWORD WINAPI Watch(void*)
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;)
        {
            uint64_t free = 0, reserved = 0, largest = 0;
            MEMORY_BASIC_INFORMATION m{};
            for (uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m)) == sizeof(m);)
            {
                if (m.State == MEM_FREE)
                {
                    free += m.RegionSize;
                    if (m.RegionSize > largest)
                        largest = m.RegionSize;
                }
                else if (m.State == MEM_RESERVE)
                    reserved += m.RegionSize;
                uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
                if (next <= at)
                    break;
                at = next;
            }
            g_free = static_cast<uint32_t>(free >> 20);
            g_largest = static_cast<uint32_t>(largest >> 20);
            g_reserved = static_cast<uint32_t>(reserved >> 20);
            ++g_looks;
            Sleep(1000);
        }
    }
}

coop::FarMemory WatchMemory()
{
    static bool s_started = false;
    if (!s_started)
    {
        s_started = true;
        if (HANDLE t = CreateThread(nullptr, 64 * 1024, Watch, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr))
            CloseHandle(t);
    }
    coop::FarMemory m;
    m.looks = g_looks;
    m.known = m.looks != 0;
    m.freeMb = g_free;
    m.largestMb = g_largest;
    m.reservedMb = g_reserved;
    return m;
}
