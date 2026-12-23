// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/child_finished.h"

#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <utility>

// To load an object the game makes a load task, with a task under it for each model, head and texture it needs. Each
// one, when it and everything under it is done, tells the task above and lets go of it (QueuedFile::CheckFinished).
// It is asked by the thread that finished the task and by the one that finished the last task under it. When both ask
// at the same moment, both find it done, and both tell the task above and let go of it: once too often. The loader then
// still lists a load task that is freed, and the game crashes on the next look at that object (FalloutNV.exe+4DD9D).
// So one thread at a time may ask a given task; the other waits and then finds the task above already told. Waits only
// ever go up, from a task to the one above it, so two can't wait for each other; and none is longer than kLongest: then
// it goes on as the game does.
namespace game
{
    namespace
    {
        constexpr DWORD kLongest = 100;

        // CheckFinished of each kind of file task: the plain one, then those that have their own
        constexpr uintptr_t kChecks[] = {0x00C3C930, 0x0043CA30 /* model */, 0x0043EC60 /* head */,
            0x0043F2F0 /* helmet */, 0x0043E080 /* magic item */, 0x0043E770 /* idle animation */,
            0x00446A40 /* animation list */, 0x00440780 /* the object itself */, 0x006F94E0 /* distant trees */,
            0x006F7140 /* distant land */};
        constexpr int kKinds = sizeof(kChecks) / sizeof(kChecks[0]);
        constexpr int kNeeded = 4;   // the first ones must be found

        struct Asking { void* task; DWORD thread; int depth; };
        SRWLOCK g_lock = SRWLOCK_INIT;
        Asking g_asking[64];
        std::atomic<uint32_t> g_gaveUp{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<int> g_slow{0};
        std::atomic<uint32_t> g_asked{0}, g_met{0}, g_waited{0}, g_lastMet{0};
        thread_local int t_nested = 0;
        struct Waits { std::atomic<uint32_t> count{0}; std::atomic<int64_t> sum{0}, longest{0}; };
        Waits g_waits[2];   // [on the main thread]

        double Ms(int64_t ticks)
        {
            LARGE_INTEGER second;
            QueryPerformanceFrequency(&second);
            return ticks * 1000.0 / second.QuadPart;
        }
#endif

        // Marks the task as asked by this thread. False while another thread is asking it.
        bool Begin(void* task, bool evenIfAsked, bool& marked)
        {
            const DWORD thread = GetCurrentThreadId();
            Asking* free = nullptr;
            bool another = false;
            AcquireSRWLockExclusive(&g_lock);
            for (Asking& a : g_asking)
            {
                if (a.task == task && a.thread == thread)
                {
                    ++a.depth;
                    marked = true;
                    ReleaseSRWLockExclusive(&g_lock);
                    return true;
                }
                another |= a.task == task;
                if (!a.task && !free)
                    free = &a;
            }
            const bool go = !another || evenIfAsked;
            if (go && free)
            {
                *free = {task, thread, 1};
                marked = true;
            }
            ReleaseSRWLockExclusive(&g_lock);
            return go;
        }

        void End(void* task)
        {
            const DWORD thread = GetCurrentThreadId();
            AcquireSRWLockExclusive(&g_lock);
            for (Asking& a : g_asking)
                if (a.task == task && a.thread == thread)
                {
                    if (--a.depth == 0)
                        a = {};
                    break;
                }
            ReleaseSRWLockExclusive(&g_lock);
        }

        template <int Kind>
        void __fastcall Check(void* task)
        {
            bool marked = false;
            bool begun = Begin(task, false, marked);
#ifdef NVCOOP_LAB
            ++g_asked;
            if (!begun)
            {
                ++g_met;   // with the fix off, two threads in the same task's check at once
                g_lastMet = GetTickCount();
            }
            if (!begun && g_off)
                begun = Begin(task, true, marked);
            if (!begun)
                ++g_waited;
#endif
            if (!begun)
            {
#ifdef NVCOOP_LAB
                LARGE_INTEGER from, to;
                QueryPerformanceCounter(&from);
#endif
                int tries = 0;
                for (DWORD start = GetTickCount(); !(begun = Begin(task, false, marked)) &&
                    GetTickCount() - start < kLongest;)
                    ++tries < 200 ? YieldProcessor() : Sleep(tries < 2000 ? 0 : 1);
#ifdef NVCOOP_LAB
                QueryPerformanceCounter(&to);
                Waits& w = g_waits[GetCurrentThreadId() == g_mainThread];
                const int64_t took = to.QuadPart - from.QuadPart;
                ++w.count;
                w.sum += took;
                for (int64_t was = w.longest; took > was && !w.longest.compare_exchange_weak(was, took);)
                    ;
#endif
                if (!begun)
                {
                    Begin(task, true, marked);
                    if (++g_gaveUp <= 5)
                        LOG_WARN("Loading: a finished file waited %u ms for another thread and went on without it",
                            kLongest);
                }
            }
#ifdef NVCOOP_LAB
            if (int ms = g_slow; ms && t_nested > 0)
                Sleep(ms);
            ++t_nested;
#endif
            reinterpret_cast<void(__fastcall*)(void*)>(kChecks[Kind])(task);
#ifdef NVCOOP_LAB
            --t_nested;
#endif
            if (marked)
                End(task);
        }

        template <int... Kind>
        const uintptr_t* Replacements(std::integer_sequence<int, Kind...>)
        {
            static const uintptr_t kAll[] = {reinterpret_cast<uintptr_t>(&Check<Kind>)...};
            return kAll;
        }
    }

    void FixChildFinished()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        // the read-only data holds each class's table of functions
        auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
            base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        auto* section = IMAGE_FIRST_SECTION(nt);
        struct Found { uintptr_t* at; int kind; };
        Found found[64];
        int count = 0, kinds[kKinds] = {};
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            if (section->Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE))
                continue;
            auto* words = reinterpret_cast<uintptr_t*>(base + section->VirtualAddress);
            for (uint32_t w = 0; w < section->Misc.VirtualSize / 4; ++w)
                for (int kind = 0; kind < kKinds; ++kind)
                    if (words[w] == kChecks[kind])
                    {
                        ++kinds[kind];
                        if (count < 64)
                            found[count] = {words + w, kind};
                        ++count;
                    }
        }
        bool all = count <= 64;
        for (int kind = 0; kind < kNeeded; ++kind)
            all = all && kinds[kind] > 0;
        if (!all)
        {
            LOG_WARN("Loading: the game's code isn't as expected; left alone, so two loading threads that finish a file "
                "together can still crash the game");
            return;
        }
        const uintptr_t* to = Replacements(std::make_integer_sequence<int, kKinds>{});
        int changed = 0;
        for (int i = 0; i < count; ++i)
        {
            DWORD old;
            if (!VirtualProtect(found[i].at, 4, PAGE_READWRITE, &old))
                continue;
            *found[i].at = to[found[i].kind];
            VirtualProtect(found[i].at, 4, old, &old);
            ++changed;
        }
        LOG_INFO("Loading: two threads that finish parts of the same object take turns (%d of %d kinds of file)",
            changed, count);
    }

#ifdef NVCOOP_LAB
    void LabChildFinished(bool fixed) { g_off = !fixed; }
    void LabChildSlow(int ms) { g_slow = ms; }

    std::string LabChildren()
    {
        char waits[160];
        std::snprintf(waits, sizeof(waits), " main thread waited %u times, avg %.4f ms, longest %.4f ms; others %u, avg "
            "%.4f ms, longest %.4f ms", g_waits[1].count.load(), g_waits[1].count ? Ms(g_waits[1].sum) / g_waits[1].count
            : 0.0, Ms(g_waits[1].longest), g_waits[0].count.load(), g_waits[0].count ? Ms(g_waits[0].sum) /
            g_waits[0].count : 0.0, Ms(g_waits[0].longest));
        const std::string last = g_met ? " (last " + std::to_string(GetTickCount() - g_lastMet) + " ms ago)" : "";
        return "childfix=" + std::to_string(g_off ? 0 : 1) + " slow=" + std::to_string(g_slow) + " asked=" +
            std::to_string(g_asked) + " met=" + std::to_string(g_met) + last + " waited=" + std::to_string(g_waited) +
            " gaveup=" + std::to_string(g_gaveUp) + waits;
    }
#endif
}
