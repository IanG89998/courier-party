// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/heap_guard.h"

#ifdef NVCOOP_LAB
#include "game/hook_code.h"
#include "log.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;
#endif

namespace game
{
#ifdef NVCOOP_LAB
    namespace
    {
        // MemoryManager::Deallocate and ::Size (names from the decompiled game): all the game's own memory goes through them
        constexpr uintptr_t kDeallocate = 0x00AA4060, kSize = 0x00AA44C0;
        constexpr uintptr_t kCodeStart = 0x00401000, kCodeEnd = 0x00FDF000, kDataEnd = 0x01200000;
        constexpr uint32_t kPattern = 0xDDDDDDDD;
        constexpr uint32_t kLargest = 0x1000;

        struct Held
        {
            void* block = nullptr;
            uint32_t size = 0, at = 0, thread = 0, sum = 0, was[6] = {}, callers[10] = {};
            bool filled = false;
        };

        struct Ring
        {
            std::vector<Held> held;
            size_t next = 0, looked = 0;
            uint32_t bytes = 0, mostBytes = 0;
        };

        std::mutex g_lock;
        Ring g_objects, g_rest;   // apart, so that lists and texts don't push the objects out
        std::vector<Held> g_past;   // let go already: only what is known of them
        size_t g_nextPast = 0;
        void* g_manager = nullptr;
        uint32_t g_freed = 0, g_written = 0, g_twice = 0;
        volatile bool g_on = false, g_fill = true;
        bool g_in = false;
        uintptr_t g_ourStart = 0, g_ourEnd = 0;
        void(__thiscall* g_deallocate)(void*, void*) = nullptr;

        std::string Words(const uint32_t* w, uint32_t n)
        {
            std::string out;
            char one[12];
            for (uint32_t i = 0; i < n; ++i)
                snprintf(one, sizeof(one), " %08X", w[i]), out += one;
            return out;
        }

        // Places in code, ours as "ours+offset", as the map file has them.
        std::string Places(const uint32_t (&callers)[10])
        {
            std::string out;
            char one[24];
            for (uint32_t c : callers)
                if (c)
                    snprintf(one, sizeof(one), c >= g_ourStart && c < g_ourEnd ? " ours+%X" : " +%X",
                        c - (c >= g_ourStart && c < g_ourEnd ? g_ourStart : 0x00400000)), out += one;
            return out;
        }

        bool AfterCall(uintptr_t at)
        {
            const auto* p = reinterpret_cast<const uint8_t*>(at);
            return p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10) || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) ||
                (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10);
        }

        void Callers(const uint32_t* stack, uint32_t (&out)[10])
        {
            const auto* end = reinterpret_cast<const uint32_t*>(__readfsdword(4));   // the stack's upper end
            int n = 0;
            for (const uint32_t* at = stack; at < end && at < stack + 260 && n < 10; ++at)
                if (((*at >= kCodeStart + 8 && *at < kCodeEnd) || (*at >= g_ourStart + 0x1008 && *at < g_ourEnd)) && AfterCall(*at))
                    out[n++] = *at;
        }

        uint32_t Sum(const uint32_t* w, uint32_t words)
        {
            uint32_t sum = 2166136261u;
            for (uint32_t i = 0; i < words; ++i)
                sum = (sum ^ w[i]) * 16777619u;
            return sum;
        }

        std::string Text(const Held& h)
        {
            char head[120];
            snprintf(head, sizeof(head), "block %p, %u bytes, freed %u ms ago by thread %u, it held", h.block, h.size,
                GetTickCount() - h.at, h.thread);
            return head + Words(h.was, (std::min)(h.size / 4, 6u)) + "; freed from" + Places(h.callers);
        }

        void LookAt(Held& h)
        {
            auto* w = static_cast<uint32_t*>(h.block);
            const uint32_t words = h.size / 4;
            uint32_t first = 0;
            if (h.filled)
                while (first < words && w[first] == kPattern)
                    ++first;
            else if (Sum(w, words) == h.sum)
                first = words;
            else   // which word is only known for the first six
                while (first < words && first < 6 && w[first] == h.was[first])
                    ++first;
            if (first >= words)
                return;
            if (++g_written <= 60)
                LOG_ERROR("Heap: freed memory was written to: at +%X:%s; %s", first * 4,
                    Words(w + first, (std::min)(words - first, 4u)).c_str(), Text(h).c_str());
            if (h.filled)
                __stosd(reinterpret_cast<unsigned long*>(w), kPattern, words);
            else
                h.sum = Sum(w, words), std::memcpy(h.was, w, (std::min)(h.size, 24u));
        }

        // Takes the block out of the ring; whoever calls gives it back to the game once g_lock is let go.
        void* TakeOut(Ring& ring, Held& h)
        {
            if (!h.block)
                return nullptr;
            LookAt(h);
            void* block = h.block;
            ring.bytes -= h.size;
            g_past[g_nextPast] = h;
            g_nextPast = (g_nextPast + 1) % g_past.size();
            h.block = nullptr;
            return block;
        }

        void __fastcall DeallocateHook(void* self, void*, void* block)
        {
            if (!g_on || !block)
                return g_deallocate(self, block);
            const uint32_t size = reinterpret_cast<uint32_t(__thiscall*)(void*, const void*)>(kSize)(self, block);
            if (size < 8 || size > kLargest)
                return g_deallocate(self, block);
            Held h;
            Callers(static_cast<const uint32_t*>(_AddressOfReturnAddress()), h.callers);
            h.block = block;
            h.size = size;
            h.at = GetTickCount();
            h.thread = GetCurrentThreadId();
            auto* w = static_cast<uint32_t*>(block);
            std::memcpy(h.was, w, (std::min)(size, 24u));
            void* back[64];
            int n = 0;
            {
                std::lock_guard<std::mutex> hold(g_lock);
                ++g_freed;
                g_manager = self;
                if (w[0] == kPattern && w[1] == kPattern)   // most likely one we hold
                    for (Ring* ring : {&g_objects, &g_rest})
                        for (const Held& old : ring->held)
                            if (old.block == block)
                            {
                                if (++g_twice <= 30)
                                    LOG_ERROR("Heap: a block is freed twice, now by thread %u from%s; the first time: %s", h.thread,
                                        Places(h.callers).c_str(), Text(old).c_str());
                                return;
                            }
                h.filled = g_fill;
                if (h.filled)
                    __stosd(reinterpret_cast<unsigned long*>(w), kPattern, size / 4);
                else
                    h.sum = Sum(w, size / 4);
                Ring& ring = h.was[0] >= kCodeEnd && h.was[0] < kDataEnd ? g_objects : g_rest;   // starts with a class's table
                if (void* old = TakeOut(ring, ring.held[ring.next]))
                    back[n++] = old;
                for (size_t i = 1; ring.bytes + size > ring.mostBytes && i < ring.held.size() && n < 64; ++i)
                    if (void* old = TakeOut(ring, ring.held[(ring.next + i) % ring.held.size()]))
                        back[n++] = old;
                ring.held[ring.next] = h;
                ring.next = (ring.next + 1) % ring.held.size();
                ring.bytes += size;
            }
            for (int i = 0; i < n; ++i)
                g_deallocate(self, back[i]);
        }

        // How many bytes the first whole instructions take, 5 or more; 0 if there is one we don't know here.
        size_t StartLength(const uint8_t* p)
        {
            size_t n = 0;
            while (n < 5)
            {
                const uint8_t* at = p + n;
                if (at[0] >= 0x50 && at[0] <= 0x57)
                    n += 1;
                else if (at[0] == 0x8B && at[1] == 0xEC)
                    n += 2;
                else if (at[0] == 0x6A)
                    n += 2;
                else if (at[0] == 0x83 && at[1] == 0xEC)
                    n += 3;
                else if ((at[0] == 0x89 || at[0] == 0x8B) && (at[1] & 0xC7) == 0x45)   // mov with [ebp+x]
                    n += 3;
                else if (at[0] == 0x83 && at[1] == 0x7D)   // cmp [ebp+x], n
                    n += 4;
                else if (at[0] == 0x81 && at[1] == 0xEC)
                    n += 6;
                else
                    return 0;
            }
            return n;
        }

        // BSPortalGraph::AddOccluder and ::RemoveOccluder, and BSOcclusionPlane's deleting destructor
        constexpr uintptr_t kAddOccluder = 0x00C5AE70, kRemoveOccluder = 0x00C5AEC0, kDeletePlane = 0x004A6110;
        constexpr uint32_t kOccluders = 0x8;   // the graph's list, first node: next, before, plane

        struct Plane
        {
            void* graph = nullptr;
            uint32_t added = 0, removed = 0, addedAt = 0, removedAt = 0, addedBy[10] = {}, removedBy[10] = {};
        };

        std::mutex g_planesLock;
        std::unordered_map<void*, Plane> g_planes;
        uint32_t g_planesAdded = 0, g_planesDeleted = 0, g_planesListed = 0;
        bool g_unlist = false;
        void(__thiscall* g_addOccluder)(void*, void*) = nullptr;
        void(__thiscall* g_removeOccluder)(void*, void*) = nullptr;
        void*(__thiscall* g_deletePlane)(void*, uint32_t) = nullptr;

        // How often a graph lists a plane; -1 if the graph is gone.
        int Listed(void* graph, void* plane)
        {
            int n = 0, nodes = 0;
            __try
            {
                for (auto* node = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(graph) + kOccluders); node && nodes < 20000;
                    node = reinterpret_cast<uint32_t*>(node[0]), ++nodes)
                    n += node[2] == reinterpret_cast<uint32_t>(plane);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
            return n;
        }

        void __fastcall AddOccluderHook(void* graph, void*, void* plane)
        {
            if (plane)
            {
                std::lock_guard<std::mutex> hold(g_planesLock);
                Plane& p = g_planes[plane];
                p.graph = graph;
                ++p.added;
                ++g_planesAdded;
                p.addedAt = GetTickCount();
                std::memset(p.addedBy, 0, sizeof(p.addedBy));
                Callers(static_cast<const uint32_t*>(_AddressOfReturnAddress()), p.addedBy);
            }
            g_addOccluder(graph, plane);
        }

        void __fastcall RemoveOccluderHook(void* graph, void*, void* plane)
        {
            if (plane)
            {
                std::lock_guard<std::mutex> hold(g_planesLock);
                if (auto it = g_planes.find(plane); it != g_planes.end())
                {
                    ++it->second.removed;
                    it->second.removedAt = GetTickCount();
                    std::memset(it->second.removedBy, 0, sizeof(it->second.removedBy));
                    Callers(static_cast<const uint32_t*>(_AddressOfReturnAddress()), it->second.removedBy);
                }
            }
            g_removeOccluder(graph, plane);
        }

        void* __fastcall DeletePlaneHook(void* plane, void*, uint32_t flags)
        {
            Plane p;
            {
                std::lock_guard<std::mutex> hold(g_planesLock);
                ++g_planesDeleted;
                if (auto it = g_planes.find(plane); it != g_planes.end())
                    p = it->second, g_planes.erase(it);
            }
            if (const int listed = p.graph ? Listed(p.graph, plane) : 0; listed > 0)
            {
                uint32_t by[10] = {};
                Callers(static_cast<const uint32_t*>(_AddressOfReturnAddress()), by);
                if (++g_planesListed <= 40)
                    LOG_ERROR("Planes: %p is freed while graph %p still lists it %d times; added %u times, last %u ms ago from%s; "
                        "taken off %u times, last %u ms ago from%s; freed by thread %lu from%s%s", plane, p.graph, listed, p.added,
                        GetTickCount() - p.addedAt, Places(p.addedBy).c_str(), p.removed, p.removed ? GetTickCount() - p.removedAt : 0,
                        Places(p.removedBy).c_str(), GetCurrentThreadId(), Places(by).c_str(), g_unlist ? "; now taken off" : "");
                for (int i = 0; g_unlist && i < listed; ++i)
                    g_removeOccluder(p.graph, plane);
            }
            return g_deletePlane(plane, flags);
        }

        template <class Fn>
        bool HookAsItStarts(uintptr_t function, const void* to, Fn& original)
        {
            uint8_t start[16];
            std::memcpy(start, reinterpret_cast<const void*>(function), sizeof(start));
            const size_t length = StartLength(start);
            if (length && HookStart(function, start, length, to, original))
                return true;
            LOG_ERROR("Heap: the function at %08X isn't as expected: %02X %02X %02X %02X %02X %02X %02X %02X", function, start[0],
                start[1], start[2], start[3], start[4], start[5], start[6], start[7]);
            return false;
        }
    }

    std::string WatchPlanes(bool unlist)
    {
        g_unlist = unlist;
        if (!g_ourStart)
            return "no: heapguard first";
        if (!g_removeOccluder && !HookAsItStarts(kRemoveOccluder, &RemoveOccluderHook, g_removeOccluder))
            return "no: RemoveOccluder";
        if (!g_deletePlane && !HookAsItStarts(kDeletePlane, &DeletePlaneHook, g_deletePlane))
            return "no: the plane's destructor";
        if (!g_addOccluder && !HookAsItStarts(kAddOccluder, &AddOccluderHook, g_addOccluder))
            return "no: AddOccluder";
        return unlist ? "watched, taken off when freed" : "watched";
    }

    std::string HoldFreedHeap(const std::string& how)
    {
        if (how == "off")   // what is held stays held: it may be damaged
        {
            g_on = false;
            return "off";
        }
        if (how != "on" && how != "keep")
            return "no: on, keep or off";
        if (!g_in)
        {
            const auto* at = reinterpret_cast<const uint8_t*>(kDeallocate);
            const size_t length = StartLength(at);
            uint8_t start[16];
            std::memcpy(start, at, sizeof(start));
            if (!length)
            {
                LOG_ERROR("Heap: the game's free function isn't as expected: %02X %02X %02X %02X %02X %02X %02X %02X", at[0], at[1],
                    at[2], at[3], at[4], at[5], at[6], at[7]);
                return "no: the free function isn't as expected";
            }
            g_ourStart = reinterpret_cast<uintptr_t>(&__ImageBase);
            g_ourEnd = g_ourStart + reinterpret_cast<const IMAGE_NT_HEADERS*>(g_ourStart + __ImageBase.e_lfanew)->OptionalHeader.SizeOfImage;
            g_objects.held.resize(120000);
            g_objects.mostBytes = 48u << 20;
            g_rest.held.resize(120000);
            g_rest.mostBytes = 24u << 20;
            g_past.resize(150000);
            // nothing may ever lie where the pattern leads as an address
            void* nowhere = VirtualAlloc(reinterpret_cast<void*>(0xDDD00000), 0x200000, MEM_RESERVE, PAGE_NOACCESS);
            if (!HookStart(kDeallocate, start, length, &DeallocateHook, g_deallocate))
                return "no: the free function can't be changed";
            LOG_INFO("Heap: what the game frees is held back from now (lab, %s); the pattern's address %s", how.c_str(),
                nowhere ? "is kept empty" : "could NOT be kept empty");
            g_in = true;
        }
        g_fill = how == "on";
        g_on = true;
        return how;
    }

    void CheckFreedHeap()
    {
        if (!g_on)
            return;
        std::lock_guard<std::mutex> hold(g_lock);
        for (Ring* ring : {&g_objects, &g_rest})
            for (int i = 0; i < 8000; ++i)
            {
                ring->looked = (ring->looked + 1) % ring->held.size();
                if (Held& h = ring->held[ring->looked]; h.block)
                    LookAt(h);
            }
    }

    std::string FreedHeapText()
    {
        if (!g_in)
            return " heapguard=off";
        std::lock_guard<std::mutex> hold(g_lock);
        const uint32_t now = GetTickCount();
        auto oldest = [&](const Ring& ring) {
            uint32_t most = 0;
            for (const Held& h : ring.held)
                if (h.block)
                    most = (std::max)(most, now - h.at);
            return most;
        };
        char out[340];
        snprintf(out, sizeof(out), " heapguard=%s heap_freed=%u heap_objects_kb=%u heap_objects_ms=%u heap_rest_kb=%u heap_rest_ms=%u "
            "heap_written=%u heap_twice=%u planes_added=%u planes_deleted=%u planes_freed_listed=%u", !g_on ? "off" : g_fill ? "on" : "keep", g_freed, g_objects.bytes >> 10, oldest(g_objects),
            g_rest.bytes >> 10, oldest(g_rest), g_written, g_twice, g_planesAdded, g_planesDeleted,
            g_planesListed);
        return out;
    }

    void LogFreedHeap(const uint32_t* values, int count)
    {
        std::unique_lock<std::mutex> hold(g_lock, std::try_to_lock);   // the crash may be in here
        if (!hold.owns_lock() || !g_in)
            return;
        LOG_ERROR("Lab:%s", [&] { char t[90]; snprintf(t, sizeof(t), " the game's heap: freed=%u written=%u twice=%u", g_freed,
            g_written, g_twice); return std::string(t); }().c_str());
        std::vector<const Held*> said;
        for (int i = 0; i < count && said.size() < 16; ++i)
        {
            const Held* newest = nullptr;
            bool held = false;
            auto look = [&](const std::vector<Held>& ring, bool now)
            {
                for (const Held& h : ring)
                    if (uint32_t at = reinterpret_cast<uintptr_t>(h.block); at && values[i] - at < h.size &&
                        (!newest || static_cast<int32_t>(h.at - newest->at) > 0))
                        newest = &h, held = now;
            };
            look(g_objects.held, true);
            look(g_rest.held, true);
            if (!newest)
                look(g_past, false);
            if (!newest || std::find(said.begin(), said.end(), newest) != said.end())
                continue;
            said.push_back(newest);
            char where[24];
            snprintf(where, sizeof(where), i < 6 ? "register %d" : "stack %d", i < 6 ? i : i - 6);
            LOG_ERROR("Lab: %08X (%s) is in memory the game freed (%s): %s", values[i], where,
                held ? "still kept back" : "may be in use again", Text(*newest).c_str());
        }
    }
#else
    std::string HoldFreedHeap(const std::string&) { return "lab builds only"; }
    std::string WatchPlanes(bool) { return "lab builds only"; }
    void CheckFreedHeap() {}
    std::string FreedHeapText() { return ""; }
    void LogFreedHeap(const uint32_t*, int) {}
#endif
}
