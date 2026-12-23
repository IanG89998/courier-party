// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/sweep_check.h"

#ifdef NVCOOP_LAB
#include "log.h"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#endif

namespace game
{
#ifdef NVCOOP_LAB
    namespace
    {
        // Havok 7.1's hkp3AxisSweep, layout and functions as in the decompiled 0x00D14600 (removeObject) and 0x00D16300
        // (castRay): bodies at +A0, each with its places in the three lists; the lists from +AC on
        struct Node { uint16_t minY, minZ, maxY, maxZ, minX, maxX; uint32_t* handle; };
        struct End { uint16_t position, node; };
        struct Ends { End* data; int count, capacity; };
        struct Sweep { uint8_t before[0xA0]; Node* nodes; int count, capacity; Ends axis[3]; };
        static_assert(sizeof(Node) == 16 && offsetof(Sweep, nodes) == 0xA0 && offsetof(Sweep, axis) == 0xAC);
        struct List { uint32_t** data; int count; };

        enum { kAddFixed, kAdd, kAddMany, kRemove, kRemoveMany, kUpdate, kUpdateFixed, kRay, kCalls };
        // places in the class's function table; physics_list.cpp may have put its own in some, so the call goes on to what was there
        constexpr uintptr_t kPlaces[kCalls] = {0x010CD5DC, 0x010CD5E0, 0x010CD5E4, 0x010CD5E8, 0x010CD5EC, 0x010CD5F4, 0x010CD5F8,
            0x010CD628};
        uintptr_t g_next[kCalls] = {};
        const char* const kNames[kCalls] = {"add (fixed)", "add", "add many", "remove", "remove many", "update", "update (fixed)", "ray"};

        struct Seen { std::string name; bool broken = false; int writers = 0, readers = 0; DWORD writer = 0; const char* doing = ""; bool alone = true; };
        std::mutex g_lock;
        std::map<const Sweep*, Seen> g_seen;
        volatile bool g_on = false;
        bool g_in = false;
        std::atomic<uint32_t> g_looks{0}, g_broken{0}, g_strangers{0}, g_met{0}, g_said{0};

        std::string Callers(const void* from)
        {
            const auto* stack = static_cast<const uint32_t*>(from);
            const auto* end = reinterpret_cast<const uint32_t*>(__readfsdword(4));   // the stack's upper end
            std::string out;
            char one[12];
            int n = 0;
            uint32_t last = 0;
            for (const uint32_t* at = stack; at < end && at < stack + 400 && n < 16; ++at)
                if (*at >= 0x00401000 && *at < 0x00FDF000 && *at != last)
                    snprintf(one, sizeof(one), " %08X", last = *at), out += one, ++n;
            return out;
        }

        bool Look(const Sweep* s, char (&out)[200])
        {
            __try
            {
                for (int a = 0; a < 3; ++a)
                {
                    const Ends& e = s->axis[a];
                    for (int i = 0; i < e.count; ++i)
                        if (e.data[i].node >= s->count)
                        {
                            snprintf(out, sizeof(out), "list %d place %d of %d names body %u, but there are %d", a, i, e.count,
                                e.data[i].node, s->count);
                            return false;
                        }
                    if (e.count != 2 * s->count)
                    {
                        snprintf(out, sizeof(out), "list %d has %d places for %d bodies", a, e.count, s->count);
                        return false;
                    }
                }
                for (int i = 0; i < s->count; ++i)
                {
                    const Node& n = s->nodes[i];
                    const uint16_t at[3][2] = {{n.minX, n.maxX}, {n.minY, n.maxY}, {n.minZ, n.maxZ}};
                    for (int a = 0; a < 3; ++a)
                        for (int side = 0; side < 2; ++side)
                            if (at[a][side] >= s->axis[a].count || s->axis[a].data[at[a][side]].node != i)
                            {
                                snprintf(out, sizeof(out), "body %d of %d isn't at its place %u in list %d", i, s->count,
                                    at[a][side], a);
                                return false;
                            }
                    if (i && n.handle && !(reinterpret_cast<uint32_t>(n.handle) & 1) && *n.handle != static_cast<uint32_t>(i))
                    {
                        snprintf(out, sizeof(out), "body %d of %d calls itself %u (%p)", i, s->count, *n.handle, n.handle);
                        return false;
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                snprintf(out, sizeof(out), "can't be read");
                return false;
            }
        }

        // whether the body is in these lists at the number it carries
        bool Holds(const Sweep* s, const uint32_t* handle, uint32_t& number)
        {
            __try
            {
                number = *handle;
                return number < static_cast<uint32_t>(s->count) && s->nodes[number].handle == handle;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                number = 0xFFFFFFFF;
                return false;
            }
        }

        void Begin(const Sweep* s, int call, const void* stack)
        {
            std::lock_guard<std::mutex> hold(g_lock);
            Seen& seen = g_seen[s];
            const DWORD me = GetCurrentThreadId();
            const bool ray = call == kRay;
            // physics_list.cpp lets the others wait for each other below us, so only these can really meet something
            const bool alone = call != kUpdate && call != kUpdateFixed && call != kAddFixed;
            if ((seen.writers && seen.writer != me && !(alone && seen.alone)) || (!ray && !alone && seen.readers))
            {
                ++g_met;
                if (++g_said <= 60)
                    LOG_ERROR("Sweep: two threads at once in the lists of %s (%p): \"%s\" on thread %lu while %s; from%s",
                        seen.name.c_str(), s, kNames[call], me, seen.writers ? seen.doing : "a ray is cast", Callers(stack).c_str());
            }
            if (ray)
                ++seen.readers;
            else
                ++seen.writers, seen.writer = me, seen.doing = kNames[call], seen.alone = alone;
        }

        void Done(const Sweep* s, int call, int bodies, int before, const void* stack)
        {
            std::lock_guard<std::mutex> hold(g_lock);
            Seen& seen = g_seen[s];
            if (call == kRay)
            {
                --seen.readers;
                return;
            }
            --seen.writers;
            if (seen.broken)
                return;
            ++g_looks;
            char fault[200];
            if (Look(s, fault))
                return;
            seen.broken = true;
            ++g_broken;
            LOG_ERROR("Sweep: the lists of %s (%p) are wrong after \"%s\" of %d (%d bodies before, %d now), thread %lu: %s; from%s",
                seen.name.c_str(), s, kNames[call], bodies, before, s->count, GetCurrentThreadId(), fault, Callers(stack).c_str());
        }

        void Stranger(const Sweep* s, int call, const uint32_t* handle, const void* stack)
        {
            uint32_t number = 0;
            if (Holds(s, handle, number))
                return;
            ++g_strangers;
            if (++g_said > 60)
                return;
            std::lock_guard<std::mutex> hold(g_lock);
            std::string other;
            for (auto& [o, seen] : g_seen)
                if (o != s && Holds(o, handle, number))
                    other = ", which " + seen.name + " holds";
            LOG_ERROR("Sweep: \"%s\" in the lists of %s (%p, %d bodies) of a body they don't hold: %p, number %u%s; thread %lu, from%s",
                kNames[call], g_seen[s].name.c_str(), s, s->count, handle, number, other.c_str(), GetCurrentThreadId(),
                Callers(stack).c_str());
        }

        template <int call>
        void __fastcall Three(Sweep* s, void*, void* a, void* b, void* c)
        {
            auto next = reinterpret_cast<void(__thiscall*)(Sweep*, void*, void*, void*)>(g_next[call]);
            if (!g_on)
                return next(s, a, b, c);
            const void* stack = _AddressOfReturnAddress();
            const int before = s->count;
            Begin(s, call, stack);
            next(s, a, b, c);
            Done(s, call, call == kAddMany ? static_cast<List*>(a)->count : 1, before, stack);
        }

        void __fastcall Remove(Sweep* s, void*, uint32_t* body, void* pairs)
        {
            auto next = reinterpret_cast<void(__thiscall*)(Sweep*, void*, void*)>(g_next[kRemove]);
            if (!g_on)
                return next(s, body, pairs);
            const void* stack = _AddressOfReturnAddress();
            const int before = s->count;
            Begin(s, kRemove, stack);
            Stranger(s, kRemove, body, stack);
            next(s, body, pairs);
            Done(s, kRemove, 1, before, stack);
        }

        void __fastcall RemoveMany(Sweep* s, void*, List* bodies, void* pairs)
        {
            auto next = reinterpret_cast<void(__thiscall*)(Sweep*, void*, void*)>(g_next[kRemoveMany]);
            if (!g_on)
                return next(s, bodies, pairs);
            const void* stack = _AddressOfReturnAddress();
            const int before = s->count, n = bodies->count;
            Begin(s, kRemoveMany, stack);
            for (int i = 0; i < n; ++i)
                Stranger(s, kRemoveMany, bodies->data[i], stack);
            next(s, bodies, pairs);
            Done(s, kRemoveMany, n, before, stack);
        }

        template <int call>
        void __fastcall Update(Sweep* s, void*, uint32_t** bodies, void* boxes, int n, void* added, void* removed)
        {
            auto next = reinterpret_cast<void(__thiscall*)(Sweep*, void*, void*, int, void*, void*)>(g_next[call]);
            if (!g_on)
                return next(s, bodies, boxes, n, added, removed);
            const void* stack = _AddressOfReturnAddress();
            const int before = s->count;
            Begin(s, call, stack);
            for (int i = 0; i < n; ++i)
                Stranger(s, call, bodies[i], stack);
            next(s, bodies, boxes, n, added, removed);
            Done(s, call, n, before, stack);
        }

        const void* const kOurs[kCalls] = {&Three<kAddFixed>, &Three<kAdd>, &Three<kAddMany>, &Remove, &RemoveMany,
            &Update<kUpdate>, &Update<kUpdateFixed>, &Three<kRay>};
    }

    std::string WatchSweeps(bool on)
    {
        if (on && !g_in)
        {
            auto word = [](uintptr_t at) { return *reinterpret_cast<uintptr_t*>(at); };
            if (word(kPlaces[kAddFixed]) != 0x00D114E0 || word(kPlaces[kUpdate]) != 0x00D12040)
                return "no: the sweep's function table isn't as expected";
            void* first = reinterpret_cast<void*>(kPlaces[0]);
            const size_t size = kPlaces[kRay] + 4 - kPlaces[0];
            DWORD old;
            if (!VirtualProtect(first, size, PAGE_READWRITE, &old))
                return "no: the sweep's function table can't be changed";
            for (int c = 0; c < kCalls; ++c)
            {
                g_next[c] = word(kPlaces[c]);
                *reinterpret_cast<uintptr_t*>(kPlaces[c]) = reinterpret_cast<uintptr_t>(kOurs[c]);
            }
            VirtualProtect(first, size, old, &old);
            g_in = true;
            LOG_INFO("Sweep: watching the sorted lists of the physics worlds (lab)");
        }
        g_on = on;
        return on ? "on" : "off";
    }

    void NameSweep(void* physics, const char* name)
    {
        if (!g_on || !physics)
            return;
        void* world = *reinterpret_cast<void**>(static_cast<char*>(physics) + 8);
        if (!world)
            return;
        const auto* s = *reinterpret_cast<const Sweep* const*>(static_cast<char*>(world) + 0x58);
        std::lock_guard<std::mutex> hold(g_lock);
        if (auto it = g_seen.find(s); it != g_seen.end())
            it->second.name = name;
    }

    std::string SweepText()
    {
        char out[160];
        snprintf(out, sizeof(out), " sweep=%s sweep_looks=%u sweep_broken=%u sweep_strangers=%u sweep_met=%u", g_on ? "on" : "off",
            g_looks.load(), g_broken.load(), g_strangers.load(), g_met.load());
        return out;
    }
#else
    std::string WatchSweeps(bool) { return ""; }
    void NameSweep(void*, const char*) {}
    std::string SweepText() { return ""; }
#endif
}
