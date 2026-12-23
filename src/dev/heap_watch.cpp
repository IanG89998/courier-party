// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "dev/heap_watch.h"

#include "log.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#pragma optimize("y", off)   // WhoAsked goes up by the saved frame pointers, ours too

namespace dev
{
    namespace
    {
        constexpr uint32_t kNodes = 800000, kBuckets = 1u << 18, kSites = 1u << 14, kRanges = 8192;
        constexpr int kDepth = 3;   // of the code places kept for each block

        struct Node { uintptr_t at; uint32_t size, site, next; };
        struct Site { uintptr_t code[kDepth]; uint32_t bytes, count; bool used; };
        struct Range { uintptr_t at; uint32_t size, site; };

        Node* g_nodes = nullptr;
        uint32_t* g_buckets = nullptr;
        Site* g_sites = nullptr;
        Range* g_ranges = nullptr;
        uint32_t g_free = 0, g_lost = 0, g_oldFreed = 0, g_oldFreedCount = 0;
        volatile LONG g_lock = 0;
        volatile bool g_on = false;
        struct Span { uintptr_t from, to; };
        Span g_system[16] = {};   // Windows' own DLLs between the heap and whoever asked
        Span g_ntdll = {};        // its heap functions call themselves: only the outer call is noted, or a block counts twice
        int g_systemCount = 0;

        // Nothing under it may allocate
        struct Locked
        {
            Locked() { while (InterlockedExchange(&g_lock, 1)) SwitchToThread(); }
            ~Locked() { InterlockedExchange(&g_lock, 0); }
        };

        bool IsSystem(uintptr_t code)
        {
            for (int i = 0; i < g_systemCount; ++i)
                if (code >= g_system[i].from && code < g_system[i].to)
                    return true;
            return false;
        }

        // The first code places outside Windows' own DLLs, going up the stack by the saved frame pointers
        __declspec(noinline) void WhoAsked(uintptr_t first, uintptr_t frame, uintptr_t (&code)[kDepth])
        {
            const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
            const uintptr_t top = reinterpret_cast<uintptr_t>(tib->StackBase);
            int n = 0;
            uintptr_t at = first, low = reinterpret_cast<uintptr_t>(&n);
            for (int i = 0; i < 32 && n < kDepth; ++i)
            {
                if (at && !IsSystem(at) && (!n || code[n - 1] != at))
                    code[n++] = at;
                if (frame <= low || frame + 8 > top || (frame & 3))
                    break;
                at = reinterpret_cast<const uintptr_t*>(frame)[1];
                low = frame;
                frame = reinterpret_cast<const uintptr_t*>(frame)[0];
            }
            if (!n)
                code[0] = first;
        }

        bool FromNtdll(const void* code)
        {
            auto at = reinterpret_cast<uintptr_t>(code);
            return at >= g_ntdll.from && at < g_ntdll.to;
        }

        uint32_t SiteOf(const uintptr_t (&code)[kDepth])
        {
            uint32_t h = 2166136261u;
            for (uintptr_t c : code)
                h = (h ^ static_cast<uint32_t>(c)) * 16777619u;
            for (uint32_t i = 0; i < 64; ++i)
            {
                uint32_t s = (h + i) & (kSites - 1);
                if (!s)
                    continue;   // 0: the places that found no room
                if (!g_sites[s].used)
                {
                    std::memcpy(g_sites[s].code, code, sizeof(code));
                    g_sites[s].used = true;
                    return s;
                }
                if (!std::memcmp(g_sites[s].code, code, sizeof(code)))
                    return s;
            }
            return 0;
        }

        uint32_t BucketOf(uintptr_t at) { return (static_cast<uint32_t>(at >> 3) * 2654435761u) >> 14; }

        void Made(uintptr_t at, size_t size, const uintptr_t (&code)[kDepth])
        {
            Locked lock;
            if (!g_free)
            {
                ++g_lost;
                return;
            }
            uint32_t n = g_free;
            g_free = g_nodes[n].next;
            uint32_t s = SiteOf(code), b = BucketOf(at);
            g_nodes[n] = {at, static_cast<uint32_t>(size), s, g_buckets[b]};
            g_buckets[b] = n;
            g_sites[s].bytes += static_cast<uint32_t>(size);
            ++g_sites[s].count;
        }

        // False: made before we looked
        bool Gone(uintptr_t at)
        {
            Locked lock;
            for (uint32_t* link = &g_buckets[BucketOf(at)]; *link; link = &g_nodes[*link].next)
            {
                uint32_t n = *link;
                if (g_nodes[n].at != at)
                    continue;
                *link = g_nodes[n].next;
                Site& s = g_sites[g_nodes[n].site];
                s.bytes -= g_nodes[n].size;
                --s.count;
                g_nodes[n].next = g_free;
                g_free = n;
                return true;
            }
            return false;
        }

        using AllocFn = void*(NTAPI*)(void*, ULONG, SIZE_T);
        using ReAllocFn = void*(NTAPI*)(void*, ULONG, void*, SIZE_T);
        using FreeFn = ULONG(NTAPI*)(void*, ULONG, void*);
        using SizeFn = SIZE_T(NTAPI*)(void*, ULONG, const void*);
        using RangeFn = LONG(NTAPI*)(HANDLE, void**, ULONG_PTR, SIZE_T*, ULONG, ULONG);
        using RangeFreeFn = LONG(NTAPI*)(HANDLE, void**, SIZE_T*, ULONG);
        AllocFn g_alloc = nullptr;
        ReAllocFn g_reAlloc = nullptr;
        FreeFn g_freeBlock = nullptr;
        SizeFn g_size = nullptr;
        RangeFn g_range = nullptr;
        RangeFreeFn g_rangeFree = nullptr;

        void NoteOld(void* heap, void* p)
        {
            SIZE_T size = g_size(heap, 0, p);
            Locked lock;
            g_oldFreed += size == static_cast<SIZE_T>(-1) ? 0 : static_cast<uint32_t>(size);
            ++g_oldFreedCount;
        }

        void* NTAPI Alloc(void* heap, ULONG flags, SIZE_T size)
        {
            void* p = g_alloc(heap, flags, size);
            if (p && g_on && !FromNtdll(_ReturnAddress()))
            {
                uintptr_t code[kDepth] = {};
                auto* frame = static_cast<uintptr_t*>(_AddressOfReturnAddress()) - 1;   // our own saved frame pointer
                WhoAsked(reinterpret_cast<uintptr_t>(_ReturnAddress()), *frame, code);
                Made(reinterpret_cast<uintptr_t>(p), size, code);
            }
            return p;
        }

        ULONG NTAPI Free(void* heap, ULONG flags, void* p)
        {
            if (p && g_on && !Gone(reinterpret_cast<uintptr_t>(p)) && !FromNtdll(_ReturnAddress()))
                NoteOld(heap, p);
            return g_freeBlock(heap, flags, p);
        }

        void* NTAPI ReAlloc(void* heap, ULONG flags, void* p, SIZE_T size)
        {
            if (!g_on || !p || FromNtdll(_ReturnAddress()))
                return g_reAlloc(heap, flags, p, size);
            // taken off before: once the game's call is done, another thread may have the old place already
            const SIZE_T before = g_size(heap, 0, p);
            if (!Gone(reinterpret_cast<uintptr_t>(p)))
                NoteOld(heap, p);
            void* q = g_reAlloc(heap, flags, p, size);
            uintptr_t code[kDepth] = {};
            auto* frame = static_cast<uintptr_t*>(_AddressOfReturnAddress()) - 1;
            WhoAsked(reinterpret_cast<uintptr_t>(_ReturnAddress()), *frame, code);
            Made(reinterpret_cast<uintptr_t>(q ? q : p), q ? size : before, code);
            return q;
        }

        LONG NTAPI TakeRange(HANDLE process, void** base, ULONG_PTR zero, SIZE_T* size, ULONG type, ULONG protect)
        {
            LONG r = g_range(process, base, zero, size, type, protect);
            if (r >= 0 && g_on && (type & MEM_RESERVE) && process == GetCurrentProcess())
            {
                uintptr_t code[kDepth] = {};
                auto* frame = static_cast<uintptr_t*>(_AddressOfReturnAddress()) - 1;
                WhoAsked(reinterpret_cast<uintptr_t>(_ReturnAddress()), *frame, code);
                Locked lock;
                uint32_t s = SiteOf(code);
                for (uint32_t i = 0; i < kRanges; ++i)
                    if (!g_ranges[i].at)
                    {
                        g_ranges[i] = {reinterpret_cast<uintptr_t>(*base), static_cast<uint32_t>(*size), s};
                        break;
                    }
            }
            return r;
        }

        LONG NTAPI GiveRange(HANDLE process, void** base, SIZE_T* size, ULONG type)
        {
            if (g_on && (type & MEM_RELEASE) && base && process == GetCurrentProcess())
            {
                Locked lock;
                for (uint32_t i = 0; i < kRanges; ++i)
                    if (g_ranges[i].at == reinterpret_cast<uintptr_t>(*base))
                        g_ranges[i].at = 0;
            }
            return g_rangeFree(process, base, size, type);
        }

        // The first 5 bytes, whole instructions, go to a piece of our own that jumps back behind them
        bool Hook(HMODULE ntdll, const char* name, const void* expected, size_t expectedLength, void* with, void** before, uint8_t* room)
        {
            auto* at = reinterpret_cast<uint8_t*>(GetProcAddress(ntdll, name));
            if (!at || std::memcmp(at, expected, expectedLength))
            {
                LOG_WARN("Heap watch: %s isn't as expected; left alone", name);
                return false;
            }
            std::memcpy(room, at, 5);
            room[5] = 0xE9;
            *reinterpret_cast<int32_t*>(room + 6) = static_cast<int32_t>(at + 5 - (room + 10));
            *before = room;
            uint8_t code[5] = {0xE9};
            *reinterpret_cast<int32_t*>(code + 1) = static_cast<int32_t>(static_cast<uint8_t*>(with) - (at + 5));
            DWORD old;
            if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
                return false;
            // other threads run through here: they turn in place until the rest is written
            *reinterpret_cast<volatile uint16_t*>(at) = 0xFEEB;
            FlushInstructionCache(GetCurrentProcess(), at, 5);
            std::memcpy(at + 2, code + 2, 3);
            _ReadWriteBarrier();
            *reinterpret_cast<volatile uint16_t*>(at) = *reinterpret_cast<uint16_t*>(code);
            VirtualProtect(at, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), at, 5);
            return true;
        }

        std::string ModuleOf(uintptr_t code, uintptr_t* offset = nullptr)
        {
            HMODULE m = nullptr;
            char path[MAX_PATH] = {};
            if (!code || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char*>(code), &m) || !m)
            {
                if (offset)
                    *offset = code;
                return "?";
            }
            if (offset)
                *offset = code - reinterpret_cast<uintptr_t>(m);
            GetModuleFileNameA(m, path, sizeof(path) - 1);
            const char* name = std::strrchr(path, '\\');
            std::string out = name ? name + 1 : path;
            std::replace(out.begin(), out.end(), ' ', '_');
            return out;
        }

        std::string PlaceOf(const Site& s)
        {
            std::string out;
            for (uintptr_t c : s.code)
            {
                if (!c)
                    break;
                uintptr_t offset = 0;
                std::string m = ModuleOf(c, &offset);
                char one[300];
                std::snprintf(one, sizeof(one), "%s%s+%X", out.empty() ? "" : "<", m.c_str(), static_cast<unsigned>(offset));
                out += one;
            }
            return out.empty() ? "?" : out;
        }

        // Where each block of the Windows heaps lies: the allocations that are theirs
        std::set<uintptr_t> HeapBases()
        {
            std::set<uintptr_t> bases;
            HANDLE heaps[128];
            DWORD n = (std::min<DWORD>)(GetProcessHeaps(128, heaps), 128);
            for (DWORD i = 0; i < n; ++i)
            {
                std::vector<uintptr_t> seen;
                seen.reserve(4096);
                if (!HeapLock(heaps[i]))
                    continue;
                PROCESS_HEAP_ENTRY e{};
                uintptr_t from = 0, to = 0;
                while (seen.size() < seen.capacity() && HeapWalk(heaps[i], &e))   // no allocation while it is locked
                {
                    auto at = reinterpret_cast<uintptr_t>(e.lpData);
                    if (at >= from && at < to)
                        continue;
                    MEMORY_BASIC_INFORMATION m{};
                    if (!VirtualQuery(e.lpData, &m, sizeof(m)) || m.State == MEM_FREE)
                        continue;
                    from = reinterpret_cast<uintptr_t>(m.BaseAddress);
                    to = from + m.RegionSize;
                    seen.push_back(reinterpret_cast<uintptr_t>(m.AllocationBase));
                }
                HeapUnlock(heaps[i]);
                bases.insert(seen.begin(), seen.end());
            }
            return bases;
        }
    }

    std::string OwnersText()
    {
        struct Holding { uintptr_t base = 0; size_t size = 0, used = 0; DWORD type = 0; bool guard = false, noAccess = true; };
        std::set<uintptr_t> heapBases = HeapBases();
        std::vector<Holding> all;
        MEMORY_BASIC_INFORMATION m{};
        size_t freeBytes = 0;
        for (uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof(m)) == sizeof(m);)
        {
            if (m.State == MEM_FREE)
                freeBytes += m.RegionSize;
            else
            {
                auto base = reinterpret_cast<uintptr_t>(m.AllocationBase);
                if (all.empty() || all.back().base != base)
                    all.push_back({base});
                Holding& h = all.back();
                h.size += m.RegionSize;
                h.used += m.State == MEM_COMMIT ? m.RegionSize : 0;
                h.type = m.Type;
                h.guard |= m.State == MEM_COMMIT && (m.Protect & PAGE_GUARD);
                h.noAccess &= m.State == MEM_COMMIT && m.Protect == PAGE_NOACCESS;
            }
            uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
            if (next <= at)
                break;
            at = next;
        }
        const bool replacer = GetModuleHandleA("nvhr_avx2.dll") || GetModuleHandleA("nvhr_avx.dll") || GetModuleHandleA("nvhr_sse.dll");
        constexpr size_t kMb = 1u << 20;
        std::map<std::string, std::pair<size_t, size_t>> by;
        for (const Holding& h : all)
        {
            const char* who = "rest";
            if (h.type == MEM_IMAGE)
                who = "dlls";
            else if (h.type == MEM_MAPPED)
                who = "files";
            else if (heapBases.count(h.base))
                who = "winheaps";
            else if (h.guard)
                who = "stacks";
            else if (h.noAccess && h.size == 8 * kMb)
                who = "labfill";
            // its blocks are 16 MB in use, its pools 16 to 128 MB set aside on 16 MB steps
            else if (replacer && h.size == 16 * kMb && h.used == h.size)
                who = "nvhrblocks";
            else if (replacer && !(h.base & (16 * kMb - 1)) && h.size >= 16 * kMb && !(h.size & (16 * kMb - 1)))
                who = "nvhrpools";
            auto& b = by[who];
            b.first += h.size;
            b.second += h.used;
        }
        char one[96];
        std::snprintf(one, sizeof(one), "owners free=%u", static_cast<unsigned>(freeBytes >> 10));
        std::string out = one;
        for (const auto& [who, b] : by)
        {
            std::snprintf(one, sizeof(one), " %s=%u %s_used=%u", who.c_str(), static_cast<unsigned>(b.first >> 10), who.c_str(),
                static_cast<unsigned>(b.second >> 10));
            out += one;
        }
        return out;
    }

    std::string WatchHeaps()
    {
        if (g_on)
            return "heap watch on already";
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        g_size = reinterpret_cast<SizeFn>(GetProcAddress(ntdll, "RtlSizeHeap"));
        auto take = [](size_t bytes) { return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); };
        g_nodes = static_cast<Node*>(take(sizeof(Node) * kNodes));
        g_buckets = static_cast<uint32_t*>(take(sizeof(uint32_t) * kBuckets));
        g_sites = static_cast<Site*>(take(sizeof(Site) * kSites));
        g_ranges = static_cast<Range*>(take(sizeof(Range) * kRanges));
        auto* room = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (!g_size || !g_nodes || !g_buckets || !g_sites || !g_ranges || !room)
            return "no room for the heap watch";
        for (uint32_t i = 1; i + 1 < kNodes; ++i)
            g_nodes[i].next = i + 1;
        g_free = 1;
        for (const char* name : {"ntdll.dll", "kernel32.dll", "kernelbase.dll", "ucrtbase.dll", "msvcrt.dll", "msvcr90.dll",
                 "msvcr100.dll", "msvcr120.dll", "msvcp140.dll", "vcruntime140.dll", "combase.dll", "rpcrt4.dll"})
            if (HMODULE h = GetModuleHandleA(name))
            {
                auto at = reinterpret_cast<uintptr_t>(h);
                auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS*>(at + reinterpret_cast<const IMAGE_DOS_HEADER*>(h)->e_lfanew);
                g_system[g_systemCount++] = {at, at + pe->OptionalHeader.SizeOfImage};
                if (h == ntdll)
                    g_ntdll = g_system[g_systemCount - 1];
            }
        const uint8_t start[] = {0x8B, 0xFF, 0x55, 0x8B, 0xEC};   // mov edi, edi; push ebp; mov ebp, esp
        const uint8_t call[] = {0xB8};                            // mov eax, <number of the call>
        // freeing first: a block noted and then freed unseen would look held for ever
        bool ok = Hook(ntdll, "RtlFreeHeap", start, 5, &Free, reinterpret_cast<void**>(&g_freeBlock), room) &&
            Hook(ntdll, "RtlReAllocateHeap", start, 5, &ReAlloc, reinterpret_cast<void**>(&g_reAlloc), room + 16) &&
            Hook(ntdll, "RtlAllocateHeap", start, 5, &Alloc, reinterpret_cast<void**>(&g_alloc), room + 32) &&
            Hook(ntdll, "NtFreeVirtualMemory", call, 1, &GiveRange, reinterpret_cast<void**>(&g_rangeFree), room + 48) &&
            Hook(ntdll, "NtAllocateVirtualMemory", call, 1, &TakeRange, reinterpret_cast<void**>(&g_range), room + 64);
        g_on = ok;
        LOG_INFO("Heap watch: %s", ok ? "on" : "not on, a function could not be taken over");
        return ok ? "heap watch on" : "heap watch failed";
    }

    std::string HeapsText()
    {
        if (!g_on)
            return "heap watch off";
        // copied first: what follows allocates
        static Site s_sites[kSites];
        static Range s_ranges[kRanges];
        uint32_t lost, oldFreed, oldCount;
        {
            Locked lock;
            std::memcpy(s_sites, g_sites, sizeof(s_sites));
            std::memcpy(s_ranges, g_ranges, sizeof(s_ranges));
            lost = g_lost, oldFreed = g_oldFreed, oldCount = g_oldFreedCount;
        }
        std::set<uintptr_t> heapBases = HeapBases();
        std::map<std::string, std::pair<uint32_t, uint32_t>> by, ranges;
        std::vector<const Site*> top;
        for (const Site& s : s_sites)
            if (s.count)
            {
                auto& b = by[ModuleOf(s.code[0])];
                b.first += s.bytes;
                b.second += s.count;
                top.push_back(&s);
            }
        for (const Range& r : s_ranges)
            if (r.at && !heapBases.count(r.at))
            {
                auto& b = ranges[ModuleOf(s_sites[r.site].code[0])];
                b.first += r.size;
                ++b.second;
            }
        std::sort(top.begin(), top.end(), [](const Site* a, const Site* b) { return a->bytes > b->bytes; });
        char one[400];
        std::snprintf(one, sizeof(one), "heap lost=%u oldfreedkb=%u oldfreed=%u", lost, oldFreed >> 10, oldCount);
        std::string out = one;
        for (const auto& [who, b] : by)
            std::snprintf(one, sizeof(one), " ; dll %s kb=%u n=%u", who.c_str(), b.first >> 10, b.second), out += one;
        for (const auto& [who, b] : ranges)
            std::snprintf(one, sizeof(one), " ; range %s kb=%u n=%u", who.c_str(), b.first >> 10, b.second), out += one;
        for (size_t i = 0; i < top.size() && i < 60; ++i)
            out += " ; site " + PlaceOf(*top[i]) + " kb=" + std::to_string(top[i]->bytes >> 10) + " n=" + std::to_string(top[i]->count);
        return out;
    }
}
