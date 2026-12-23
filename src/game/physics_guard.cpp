// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/physics_guard.h"

#ifdef NVCOOP_LAB
#include "log.h"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#endif

namespace game
{
#ifdef NVCOOP_LAB
    namespace
    {
        // Havok 7.1's hkThreadMemory::deallocateChunk, replaced whole, so none of its code is needed: a cache of free
        // blocks for each of 17 sizes, and what happens when one is full (from the decompiled 0x00D2C600)
        constexpr uintptr_t kFree = 0x00D2C600, kRowFull = 0x00D2C450;
        constexpr uint32_t kPattern = 0xDDDDDDDD;
        constexpr size_t kMost = 32768;
        constexpr uint32_t kMostBytes = 32u << 20;

        struct Held
        {
            void* block = nullptr;
            int size = 0;
            uint32_t at = 0, thread = 0, core = 0, was[8] = {}, callers[8] = {};
        };

        std::mutex g_lock;
        std::vector<Held> g_ring, g_past;   // held now; let go already, only what is known of them
        std::unordered_map<void*, size_t> g_where;
        size_t g_next = 0, g_nextPast = 0;   // the oldest once the ring is full
        uint32_t g_bytes = 0, g_freed = 0, g_stale = 0, g_twice = 0, g_sizes = 0, g_skeletons = 0, g_misfilled = 0;
        volatile bool g_on = false;
        bool g_in = false;
        const char* g_lastStep = "none";
        uint32_t g_lastAt = 0;

        void Free(char* self, void* block, int size)
        {
            if (!block)
                return;
            if (size > 0x2000)
            {
                void* shared = *reinterpret_cast<void**>(self + 4);
                (*reinterpret_cast<void(__thiscall***)(void*, void*, int)>(shared))[2](shared, block, size);
                return;
            }
            int row = size <= 0x280 ? *reinterpret_cast<signed char*>(self + 0xD8 + ((size + 0xF) >> 4))
                                    : *reinterpret_cast<int*>(self + 0x104 + ((size - 1) >> 10) * 4);
            struct Row { void* first; volatile int count; };
            Row* r = reinterpret_cast<Row*>(self + 0xC) + row;
            if (r->count >= *reinterpret_cast<int*>(self + 8))
                return reinterpret_cast<void(__thiscall*)(void*, int, void*)>(kRowFull)(self, row, block);
            r->count = r->count + 1;
            *static_cast<void**>(block) = r->first;
            r->first = block;
        }

        std::string Words(const uint32_t* w, int n)
        {
            std::string out;
            char one[12];
            for (int i = 0; i < n; ++i)
                snprintf(one, sizeof(one), " %08X", w[i]), out += one;
            return out;
        }

        // addresses in the game's code on the stack above us: who called, and a few that are only left over
        void Callers(const uint32_t* stack, uint32_t (&out)[8])
        {
            const auto* end = reinterpret_cast<const uint32_t*>(__readfsdword(4));   // the stack's upper end
            int n = 0;
            for (const uint32_t* at = stack; at < end && at < stack + 160 && n < 8; ++at)
                if (*at >= 0x00401000 && *at < 0x00FDF000 && (!n || out[n - 1] != *at))
                    out[n++] = *at;
        }

        // where a block differs from the pattern, and in which bits: "+28:04000000 +2C:00000024"
        std::string Changed(const volatile uint32_t* w, int words)
        {
            std::string out;
            char one[32];
            int n = 0;
            for (int i = 0; i < words; ++i)
                if (uint32_t v = w[i]; v != kPattern && ++n <= 12)
                    snprintf(one, sizeof(one), " +%X:%08X", i * 4, v ^ kPattern), out += one;
            snprintf(one, sizeof(one), " (%d words)", n);
            return n ? out + one : "";
        }

        // Fills a block and reads it back at once. Wrong already now: no late write by the game, but this PC's processor
        // or memory (or another thread in the same microsecond), 2026-12-22.
        void Fill(void* block, int words)
        {
            __stosd(static_cast<unsigned long*>(block), kPattern, words);
            auto* w = static_cast<volatile uint32_t*>(block);
            std::string first = Changed(w, words);
            if (first.empty())
                return;
            std::string again = Changed(w, words);
            for (int i = 0; i < words; ++i)
                w[i] = kPattern;
            if (++g_misfilled <= 40)
                LOG_ERROR("Havok: a freed block isn't as just filled: %p, %d bytes, core %lu, thread %lu; bits%s; read again%s; "
                    "filled word by word%s", block, words * 4, GetCurrentProcessorNumber(), GetCurrentThreadId(), first.c_str(),
                    again.empty() ? " right" : again.c_str(), Changed(w, words).empty() ? " right" : " still wrong");
        }

        // The game deletes a ragdoll's skeleton (hkaSkeleton, 72 bytes) while the ragdoll's parts still hold it, then lets
        // go of those: each takes 1 off the count in the freed block (0x00CA2020, 0x00C76240). It does so for every
        // ragdoll, with or without us, so it is only counted; anything else written there is still reported.
        bool Skeleton(const Held& h)
        {
            auto* w = static_cast<uint32_t*>(h.block);
            uint32_t left = (h.was[1] >> 16) - 1, off = (kPattern >> 16) - (w[1] >> 16);
            if (h.size != 72 || (h.was[1] & 0xFFFF) != 72 || h.was[0] != 0x0102E388 || left > 8 || !off || off > left ||
                (w[1] & 0xFFFF) != (kPattern & 0xFFFF))
                return false;
            w[1] = kPattern;
            ++g_skeletons;
            return true;
        }

        void LookAt(Held& h, const char* step)
        {
            const auto* w = static_cast<const uint32_t*>(h.block);
            int words = h.size / 4;
            if (w[1] != kPattern)
                Skeleton(h);
            for (int i = 0; i < words; ++i)
                if (w[i] != kPattern)
                {
                    if (++g_stale <= 40)
                        LOG_ERROR("Havok: freed memory was written to, found at \"%s\" (last look \"%s\", %u ms ago): block %p, "
                            "%d bytes, at +%X:%s; bits%s; filled on core %u, now %lu; freed %u ms ago by thread %u, it held%s; freed from%s", step, g_lastStep,
                            GetTickCount() - g_lastAt, h.block, h.size, i * 4, Words(w + i, words - i < 4 ? words - i : 4).c_str(),
                            Changed(w, words).c_str(), h.core, GetCurrentProcessorNumber(),
                            GetTickCount() - h.at, h.thread, Words(h.was, 8).c_str(), Words(h.callers, 8).c_str());
                    Fill(h.block, words);
                    return;
                }
        }

        void __fastcall FreeHook(char* self, void*, void* block, int size)
        {
            if (!g_on || !block)
                return Free(self, block, size);
            uint32_t callers[8] = {};
            Callers(static_cast<const uint32_t*>(_AddressOfReturnAddress()), callers);
            std::lock_guard<std::mutex> hold(g_lock);
            ++g_freed;
            // Millions of bytes are right for one list: the new pairs while the physics world is shifted (0x00C96A20), where all
            // that ends up past the edge is put on it and overlaps (4 and 8 MB seen, 2026-12-22).
            if (size > 0x8000000 || size < 0)   // the game would crash here; the block is left alone instead
            {
                if (++g_sizes <= 20)
                    LOG_ERROR("Havok: a block with a wrong size is freed: %p, %08X bytes, thread %u:%s; from%s", block, size,
                        GetCurrentThreadId(), Words(static_cast<uint32_t*>(block), 8).c_str(), Words(callers, 8).c_str());
                return;
            }
            if (auto it = g_where.find(block); it != g_where.end())
            {
                const Held& h = g_ring[it->second];
                if (++g_twice <= 20)
                    LOG_ERROR("Havok: a block is freed twice: %p, %d bytes, now by thread %u from%s; the first time %u ms ago by "
                        "thread %u from%s, it held%s", block, size, GetCurrentThreadId(), Words(callers, 8).c_str(),
                        GetTickCount() - h.at, h.thread, Words(h.callers, 8).c_str(), Words(h.was, 8).c_str());
                return;
            }
            if (size > 0x2000 || size < 8)
                return Free(self, block, size);
            Held h;
            h.block = block;
            h.size = size;
            h.at = GetTickCount();
            h.thread = GetCurrentThreadId();
            std::memcpy(h.was, block, h.size < 32 ? h.size : 32);
            std::memcpy(h.callers, callers, sizeof(callers));
            h.core = GetCurrentProcessorNumber();
            Fill(block, h.size / 4);
            Held& slot = g_ring[g_next];
            auto letGo = [&](Held& old)
            {
                if (!old.block)
                    return;
                LookAt(old, "its turn to be used again");
                g_where.erase(old.block);
                g_bytes -= static_cast<uint32_t>(old.size);
                Free(self, old.block, old.size);
                g_past[g_nextPast] = old;
                g_nextPast = (g_nextPast + 1) % g_past.size();
                old.block = nullptr;
            };
            letGo(slot);
            for (size_t i = 1; g_bytes > kMostBytes && i < kMost; ++i)
                letGo(g_ring[(g_next + i) % kMost]);
            slot = h;
            g_where[block] = g_next;
            g_bytes += static_cast<uint32_t>(size);
            g_next = (g_next + 1) % kMost;
        }
    }

    std::string HoldFreedPhysics(bool on)
    {
        if (on && !g_in)
        {
            auto* at = reinterpret_cast<uint8_t*>(kFree);
            LOG_INFO("Havok: freed memory is held back from now (lab); its free function starts %02X %02X %02X %02X %02X %02X, "
                "before it %02X %02X", at[0], at[1], at[2], at[3], at[4], at[5], at[-2], at[-1]);
            if (at[0] == 0xE9 || (at[-1] != 0xCC && at[-1] != 0x90 && at[-3] != 0xC2 && at[-1] != 0xC3))
                return "no: the free function isn't as expected";
            g_ring.resize(kMost);
            g_past.resize(kMost * 2);
            g_where.reserve(kMost * 2);
            DWORD old;
            if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
                return "no: the free function can't be changed";
            int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&FreeHook) - (kFree + 5));
            at[0] = 0xE9;
            std::memcpy(at + 1, &rel, 4);
            VirtualProtect(at, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), at, 5);
            g_in = true;
        }
        g_on = on && g_in;   // what is held when it goes off stays held: it may be damaged
        return g_on ? "on" : "off";
    }

    void CheckFreedPhysics(const char* step)
    {
        if (!g_on)
            return;
        std::lock_guard<std::mutex> hold(g_lock);
        for (Held& h : g_ring)
            if (h.block)
                LookAt(h, step);
        g_lastStep = step;
        g_lastAt = GetTickCount();
    }

    std::string FreedPhysicsText()
    {
        std::lock_guard<std::mutex> hold(g_lock);
        char out[220];
        snprintf(out, sizeof(out), " guard=%s freed=%u held=%u held_kb=%u stale=%u skeletons=%u twice=%u sizes=%u misfilled=%u", g_on ? "on" : "off", g_freed,
            static_cast<uint32_t>(g_where.size()), g_bytes >> 10, g_stale, g_skeletons, g_twice, g_sizes, g_misfilled);
        return out;
    }

    void LogFreedPhysics(const uint32_t* values, int count)
    {
        std::unique_lock<std::mutex> hold(g_lock, std::try_to_lock);   // the crash may be in here
        if (!hold.owns_lock() || g_ring.empty())
            return;
        std::vector<const Held*> said;
        for (int i = 0; i < count && said.size() < 12; ++i)
        {
            const Held* newest = nullptr;
            bool held = false;
            auto look = [&](const std::vector<Held>& ring, bool now)
            {
                for (const Held& h : ring)
                    if (uint32_t at = reinterpret_cast<uintptr_t>(h.block); at && values[i] - at < static_cast<uint32_t>(h.size) &&
                        (!newest || static_cast<int32_t>(h.at - newest->at) > 0))
                        newest = &h, held = now;
            };
            look(g_ring, true);
            if (!newest)
                look(g_past, false);
            bool twice = false;
            for (const Held* s : said)
                twice = twice || s == newest;
            if (!newest || twice)
                continue;
            said.push_back(newest);
            LOG_ERROR("Lab: %08X is in memory Havok freed (%s): block %p, %d bytes, freed %u ms ago by thread %u, it held%s; freed "
                "from%s", values[i], held ? "still kept back" : "may be in use again", newest->block, newest->size,
                GetTickCount() - newest->at, newest->thread, Words(newest->was, 8).c_str(), Words(newest->callers, 8).c_str());
        }
    }
#else
    void LogFreedPhysics(const uint32_t*, int) {}
    std::string HoldFreedPhysics(bool) { return "lab builds only"; }
    void CheckFreedPhysics(const char*) {}
    std::string FreedPhysicsText() { return ""; }
#endif
}
