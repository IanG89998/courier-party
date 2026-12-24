// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/physics_list.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>

// The physics world keeps a list of everything in it (hkp3AxisSweep). Path finding casts its rays through that list on
// the main thread while the game's AI threads move and remove things in it; the release game has nothing to keep them
// apart. A batch removal points each entry it takes out at one of its own local variables until it is done, and a ray
// that meets one reads that as an object (FalloutNV.exe+8BF76C, +8BF835).
// A search for what lies in a box makes a table of one bit for each body, as large as the list's count says, and flips
// the bits of the body numbers it finds along the first axis. Bodies added in one batch, as a cell loads, first make the
// axis longer by two entries each and fill those in afterwards (insertTail, D11E80). A search meanwhile takes what is
// left in that memory for body numbers, up to 65535, and flips bits as far as 8 KB behind its table (1,376 such entries in
// one look, 2026-12-23). A contact list or a body there gets a wrong pointer, and the game crashes later, elsewhere
// (likely FalloutNV.exe+8FE046, +8FE112, +992745).
// So a change to the list waits for rays and searches under way, and they wait for a change under way. Only the list's own
// functions are held, a few microseconds each, and never for more than kLongest: then it goes on as the game does.
// Bodies that only move aren't held: they leave the count and the numbers as they are.
namespace game
{
    namespace
    {
        constexpr uintptr_t kAdd = 0x00D142B0, kAddBatch = 0x00D18400, kRemove = 0x00D14600, kRemoveBatch = 0x00D193E0,
            kCastRay = 0x00D16300, kMakeExtract = 0x00D159A0, kMakeExtractOf = 0x00D15F10, kQuery = 0x00D14EF0,
            kQueryCollect = 0x00D154A0, kQueryAgain = 0x00D14100, kCastBox = 0x00D16C50;
        constexpr DWORD kLongest = 100;
        constexpr int kSlots = 40;

        SRWLOCK g_list = SRWLOCK_INIT;
        thread_local int t_inside = 0;   // this thread holds it already
        std::atomic<uint32_t> g_gaveUp{0};

        // A sight or path finding ray comes with an extract of the list (calcAabbCache), made just before for the box it
        // stays in. The ray then flips one byte per body number in the extract, in memory as large as its own world's
        // list. An extract of another world, or from before something left, holds numbers past the end of that: the ray
        // damages whatever lies there. So a ray only uses an extract of its own list as it is now, else the whole list.
        struct Extract { const void* data; const void* list; uint32_t version; };
        constexpr int kExtracts = 8;
        thread_local Extract t_extracts[kExtracts];
        thread_local int t_nextExtract = 0;
        std::atomic<uint32_t> g_version{0};
        std::atomic<uint32_t> g_otherWorlds{0}, g_outdated{0};
        struct RayInput { float from[4]; int count; const void* to; int stride; const void* extract; };
        static_assert(offsetof(RayInput, extract) == 0x1C);
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_searchesOff{false};   // the second: only the searches, as before they were held
        std::atomic<bool> g_reader{false};
        std::atomic<uint32_t> g_batches{0}, g_largestBatch{0}, g_reads{0}, g_countMoved{0}, g_tooSmall{0};
        std::atomic<int> g_mostOutside{0}, g_highest{0};   // most numbers outside the table in one look, and the highest then
        std::atomic<int> g_changing{0}, g_reading{0};
        std::atomic<uint32_t> g_rays{0}, g_changes{0}, g_met{0}, g_waited{0};

        struct Waits { std::atomic<uint32_t> count{0}, over1ms{0}; std::atomic<int64_t> sum{0}, longest{0}; };
        Waits g_waits[2][2];   // [on the main thread][a change]

        double Ms(int64_t ticks)
        {
            LARGE_INTEGER second;
            QueryPerformanceFrequency(&second);
            return ticks * 1000.0 / second.QuadPart;
        }

        struct WaitClock
        {
            Waits& w;
            LARGE_INTEGER start;
            explicit WaitClock(bool change) : w(g_waits[GetCurrentThreadId() == g_mainThread][change])
            {
                QueryPerformanceCounter(&start);
            }
            ~WaitClock()
            {
                LARGE_INTEGER end;
                QueryPerformanceCounter(&end);
                int64_t took = end.QuadPart - start.QuadPart;
                ++w.count;
                w.sum += took;
                w.over1ms += Ms(took) > 1;
                for (int64_t was = w.longest; took > was && !w.longest.compare_exchange_weak(was, took);)
                    ;
            }
        };
#endif

        template <bool Change, bool Search = false>
        struct Hold
        {
            bool held = false;

            Hold()
            {
#ifdef NVCOOP_LAB
                if (t_inside == 0)
                {
                    ++(Change ? g_changes : g_rays);
                    if (Change ? g_reading > 0 || g_changing > 0 : g_changing > 0)
                        ++g_met;   // with the fix off, a ray and a change (or two changes) at once
                }
                if (m_wasOff)
                {
                    ++(Change ? g_changing : g_reading);
                    return;
                }
#endif
                if (t_inside++ > 0)
                    return;
                held = Try();
                if (!held)
                    Wait();
#ifdef NVCOOP_LAB
                ++(Change ? g_changing : g_reading);
#endif
            }

            ~Hold()
            {
#ifdef NVCOOP_LAB
                if (m_wasOff)
                {
                    --(Change ? g_changing : g_reading);
                    return;
                }
#endif
                if (--t_inside > 0)
                    return;
#ifdef NVCOOP_LAB
                --(Change ? g_changing : g_reading);
#endif
                if (held)
                    Change ? ReleaseSRWLockExclusive(&g_list) : ReleaseSRWLockShared(&g_list);
            }

            Hold(const Hold&) = delete;
            Hold& operator=(const Hold&) = delete;

        private:
#ifdef NVCOOP_LAB
            const bool m_wasOff = g_off || (Search && g_searchesOff);
#endif
            static bool Try()
            {
                return Change ? TryAcquireSRWLockExclusive(&g_list) : TryAcquireSRWLockShared(&g_list);
            }

            void Wait()
            {
#ifdef NVCOOP_LAB
                ++g_waited;
                WaitClock clock(Change);
#endif
                int tries = 0;
                for (DWORD start = GetTickCount(); !(held = Try()) && GetTickCount() - start < kLongest;)
                    ++tries < 200 ? YieldProcessor() : Sleep(0);
                if (!held && ++g_gaveUp <= 5)
                    LOG_WARN("Physics: a %s waited %u ms for the physics world's list and went on without it",
                        Change ? "change" : "ray", kLongest);
            }
        };

        void __fastcall ListAdd(void* list, void*, void* object, void* box, void* pairs)
        {
            Hold<true> hold;
            ++g_version;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*)>(kAdd)(list, object, box, pairs);
        }

        void __fastcall ListAddBatch(void* list, void*, void* objects, void* boxes, void* pairs)
        {
            Hold<true> hold;
            ++g_version;
#ifdef NVCOOP_LAB
            ++g_batches;
            const uint32_t size = static_cast<const uint32_t*>(objects)[1];
            for (uint32_t was = g_largestBatch; size > was && !g_largestBatch.compare_exchange_weak(was, size);)
                ;
#endif
            reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*)>(kAddBatch)(list, objects, boxes, pairs);
        }

        void __fastcall ListRemove(void* list, void*, void* object, void* pairs)
        {
            Hold<true> hold;
            ++g_version;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*)>(kRemove)(list, object, pairs);
        }

        void __fastcall ListRemoveBatch(void* list, void*, void* objects, void* pairs)
        {
            Hold<true> hold;
            ++g_version;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*)>(kRemoveBatch)(list, objects, pairs);
        }

        template <uintptr_t function>
        void __fastcall ListSearch(void* list, void*, void* a, void* b)
        {
            Hold<false, true> hold;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*)>(function)(list, a, b);
        }

#ifdef NVCOOP_LAB
        // Reads the list as a search does (querySingleAabb), and writes nothing: the count first, which says how many bits
        // the table gets, then the body numbers along the first axis.
        void LookAsSearch(const void* list)
        {
            struct End { uint16_t value, body; };
            auto* at = static_cast<const uint8_t*>(list);
            __try
            {
                const volatile int& bodies = *reinterpret_cast<const volatile int*>(at + 0xA4);
                const int before = bodies, room = ((before >> 5) + 8) * 32;
                const End* const first = *reinterpret_cast<const End* const volatile*>(at + 0xAC);
                const int count = *reinterpret_cast<const int*>(at + 0xB0);
                int outside = 0, highest = 0;
                for (int i = 0; i < count; ++i)
                {
                    const int body = static_cast<const volatile End*>(first)[i].body;
                    outside += body >= room;
                    highest = body > highest ? body : highest;
                }
                g_countMoved += bodies != before;
                g_tooSmall += outside > 0;
                if (outside > g_mostOutside)   // only the reader's thread writes these
                {
                    g_mostOutside = outside;
                    g_highest = highest;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ++g_tooSmall;
            }
            ++g_reads;
        }

        const void* OutdoorList()
        {
            __try
            {
                auto* world = static_cast<const char*>(reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)());
                auto* havok = world ? *reinterpret_cast<const char* const*>(world + layout::kHavokObject) : nullptr;
                return havok ? *reinterpret_cast<const void* const*>(havok + 0x58) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        DWORD WINAPI Reader(void*)
        {
            for (;;)
            {
                const void* list = g_reader ? OutdoorList() : nullptr;
                if (list)
                {
                    Hold<false, true> hold;
                    LookAsSearch(list);
                }
                for (int i = list ? 500 : 0; i > 0; --i)   // some microseconds in which a change can go ahead
                    YieldProcessor();
                if (!list)
                    Sleep(5);
            }
        }
#endif

        void __fastcall ListMakeExtract(void* list, void*, const void* box, void* extract)
        {
            Hold<false> hold;
            Extract* made = nullptr;
            for (Extract& e : t_extracts)
                if (e.data == extract)
                    made = &e;
            if (!made)
                made = &t_extracts[t_nextExtract++ % kExtracts];
            *made = {extract, list, g_version};
            reinterpret_cast<void(__thiscall*)(void*, const void*, void*)>(kMakeExtract)(list, box, extract);
        }

        bool Fits(const void* extract, const void* list)
        {
            for (const Extract& e : t_extracts)
                if (e.data == extract)
                {
                    if (e.list == list && e.version == g_version)
                        return true;
                    std::atomic<uint32_t>& count = e.list != list ? g_otherWorlds : g_outdated;
                    if (++count == 1)
                        LOG_INFO("Physics: a ray came with a part of the list %s; it uses the whole list instead",
                            e.list != list ? "of another physics world" : "from before a change");
                    return false;
                }
            return true;
        }

        void __fastcall ListCastRay(void* list, void*, RayInput* ray, void* collector, int stride)
        {
            Hold<false> hold;
            const void* extract = ray->extract;
            if (extract && !Fits(extract, list))
                ray->extract = nullptr;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*, int)>(kCastRay)(list, ray, collector, stride);
            ray->extract = extract;
        }

        // The class's table of functions: the read-only data around a pointer to the batch removal
        uintptr_t* FindTable()
        {
            auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            auto* section = IMAGE_FIRST_SECTION(nt);
            for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                if (section->Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE))
                    continue;
                auto* words = reinterpret_cast<uintptr_t*>(const_cast<uint8_t*>(base) + section->VirtualAddress);
                int count = static_cast<int>(section->Misc.VirtualSize / 4);
                for (int w = kSlots; w < count - kSlots; ++w)
                    if (words[w] == kRemoveBatch)
                        return words + w;
            }
            return nullptr;
        }

        uintptr_t* Slot(uintptr_t* around, uintptr_t function)
        {
            for (int i = -kSlots; i < kSlots; ++i)
                if (around[i] == function)
                    return around + i;
            return nullptr;
        }
    }

    void FixPhysicsList()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        const struct { uintptr_t was; const void* to; } kChange[] = {
            {kAdd, reinterpret_cast<const void*>(&ListAdd)}, {kAddBatch, reinterpret_cast<const void*>(&ListAddBatch)},
            {kRemove, reinterpret_cast<const void*>(&ListRemove)},
            {kRemoveBatch, reinterpret_cast<const void*>(&ListRemoveBatch)},
            {kCastRay, reinterpret_cast<const void*>(&ListCastRay)},
            {kMakeExtract, reinterpret_cast<const void*>(&ListMakeExtract)},
            {kMakeExtractOf, reinterpret_cast<const void*>(&ListSearch<kMakeExtractOf>)},
            {kQuery, reinterpret_cast<const void*>(&ListSearch<kQuery>)},
            {kQueryCollect, reinterpret_cast<const void*>(&ListSearch<kQueryCollect>)},
            {kQueryAgain, reinterpret_cast<const void*>(&ListSearch<kQueryAgain>)},
            {kCastBox, reinterpret_cast<const void*>(&ListSearch<kCastBox>)}};
        constexpr int kCount = sizeof(kChange) / sizeof(kChange[0]);
        uintptr_t* slots[kCount] = {};
        uintptr_t* table = FindTable();
        bool all = table != nullptr;
        for (int i = 0; all && i < kCount; ++i)
            all = (slots[i] = Slot(table, kChange[i].was)) != nullptr;
        DWORD old;
        if (!all || !VirtualProtect(table - kSlots, kSlots * 8, PAGE_READWRITE, &old))
        {
            LOG_WARN("Physics: the game's code isn't as expected; left alone, so path finding can still crash the game "
                "as things leave the world");
            return;
        }
        for (int i = 0; i < kCount; ++i)
            *slots[i] = reinterpret_cast<uintptr_t>(kChange[i].to);
        VirtualProtect(table - kSlots, kSlots * 8, old, &old);
        LOG_INFO("Physics: a path finding ray and a change to the physics world's list wait for each other (%08X)",
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(table)));
    }

#ifdef NVCOOP_LAB
    PhysicsListRead::PhysicsListRead() : held(!g_off)
    {
        if (held)
            AcquireSRWLockShared(&g_list);
    }

    PhysicsListRead::~PhysicsListRead()
    {
        if (held)
            ReleaseSRWLockShared(&g_list);
    }

    void LabPhysicsListLock(bool fixed) { g_off = !fixed; }
    void LabPhysicsSearchLock(bool fixed) { g_searchesOff = !fixed; }
    void LabPhysicsReader(bool on)
    {
        static const HANDLE s_thread = CreateThread(nullptr, 0, &Reader, nullptr, 0, nullptr);
        g_reader = on && s_thread;
    }

    std::string LabPhysicsWaits()
    {
        std::string all;
        static const char* const kNames[2][2] = {{"other-ray", "other-change"}, {"main-ray", "main-change"}};
        for (int main = 1; main >= 0; --main)
            for (int change = 0; change < 2; ++change)
            {
                const Waits& w = g_waits[main][change];
                char one[128];
                std::snprintf(one, sizeof(one), "%s%s=%u,avg %.4f ms,longest %.4f ms,over 1 ms %u", all.empty() ? "" : "; ",
                    kNames[main][change], w.count.load(), w.count ? Ms(w.sum) / w.count : 0.0, Ms(w.longest),
                    w.over1ms.load());
                all += one;
            }
        return all;
    }

    std::string LabPhysicsList()
    {
        return "raylock=" + std::to_string(g_off ? 0 : 1) + " rays=" + std::to_string(g_rays) + " changes=" +
            std::to_string(g_changes) + " met=" + std::to_string(g_met) + " waited=" + std::to_string(g_waited) +
            " gaveup=" + std::to_string(g_gaveUp) + " other_world=" + std::to_string(g_otherWorlds) + " outdated=" +
            std::to_string(g_outdated) + " searchlock=" + std::to_string(g_off || g_searchesOff ? 0 : 1) + " batches=" +
            std::to_string(g_batches) + " largest_batch=" + std::to_string(g_largestBatch) + " reads=" +
            std::to_string(g_reads) + " count_moved=" + std::to_string(g_countMoved) + " too_small=" +
            std::to_string(g_tooSmall) + " most_outside=" + std::to_string(g_mostOutside) + " highest=" +
            std::to_string(g_highest);
    }
#endif
}
