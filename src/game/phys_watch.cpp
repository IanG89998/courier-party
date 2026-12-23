// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/phys_watch.h"

#ifdef NVCOOP_LAB
#include "game/addresses.h"
#include "game/internal.h"
#include "game/physics_list.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <unordered_map>

// Tests only. The outdoor physics world keeps a list of everything in it (hkp3AxisSweep's nodes). Path finding's rays
// crashed on an entry an AI thread was taking out at that moment (FalloutNV.exe+8BF76C, +8BF835; physics_list.cpp).
// Just before path finding, each frame, this looks through the list on the main thread, as those rays do, and says so
// when it meets such an entry.
namespace game
{
    namespace
    {
        constexpr uintptr_t kPathUpdateCall = 0x0086ECE2;   // Main::OnIdle's call of PathManager::Update
        constexpr uintptr_t kFindCollidableRef = 0x0062B4E0;
        constexpr uint32_t kWorldList = 0x58, kNodes = 0xA0, kNodeCount = 0xA4;
        constexpr uint32_t kCollidableHandle = 0x14, kObjectCollidable = 0x10;

        struct Entry
        {
            uint32_t object, table, shape, user, ref, base, cell;
            int8_t type, owner;
            uint32_t seen, since;
        };

        bool g_on = false, g_said = false;
        uintptr_t g_pathUpdate = 0;
        uint32_t g_scan = 0, g_entries = 0, g_bad = 0;
        std::unordered_map<uint32_t, Entry> g_known;

        bool Read(uint32_t handle, Entry& e)
        {
            __try
            {
                e.type = *reinterpret_cast<const int8_t*>(handle + 4);
                e.owner = *reinterpret_cast<const int8_t*>(handle + 5);
                uint32_t collidable = handle + e.owner;
                e.object = collidable - kObjectCollidable;
                e.table = *reinterpret_cast<const uint32_t*>(e.object);
                e.user = *reinterpret_cast<const uint32_t*>(e.object + 0x0C);
                e.shape = *reinterpret_cast<const uint32_t*>(collidable);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool Good(const Entry& e)
        {
            return (e.type == 1 || e.type == 2) && e.owner == -static_cast<int>(kCollidableHandle) &&
                e.table >= 0x01000000 && e.table < 0x01200000;
        }

        void Name(Entry& e)
        {
            __try
            {
                auto* ref = reinterpret_cast<TESObjectREFR*(__cdecl*)(void*)>(kFindCollidableRef)(
                    reinterpret_cast<void*>(e.object + kObjectCollidable));
                if (!ref)
                    return;
                e.ref = ref->refID;
                e.base = ref->baseForm ? ref->baseForm->refID : 0;
                e.cell = ref->parentCell ? ref->parentCell->refID : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void Say(const char* what, int node, uint32_t handle, const Entry& e)
        {
            LOG_WARN("Physics: %s: entry %d at %08X: object %08X, table %08X, type %d, owner %d, shape %08X, user %08X, "
                "ref %08X of %08X in cell %08X, known for %u scans", what, node, handle, e.object, e.table, e.type,
                e.owner, e.shape, e.user, e.ref, e.base, e.cell, g_scan - e.since);
        }

        bool Nodes(const uint32_t*& nodes, int& count)
        {
            __try
            {
                char* world = reinterpret_cast<char*(__cdecl*)()>(layout::kOutdoorHavokWorld)();
                char* havok = world ? *reinterpret_cast<char**>(world + layout::kHavokObject) : nullptr;
                char* list = havok ? *reinterpret_cast<char**>(havok + kWorldList) : nullptr;
                if (!list)
                    return false;
                nodes = *reinterpret_cast<const uint32_t**>(list + kNodes);
                count = *reinterpret_cast<const int*>(list + kNodeCount);
                return nodes && count > 0 && count < 65536;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void Scan()
        {
            const uint32_t* nodes;
            int count;
            if (!Nodes(nodes, count))
                return;
            ++g_scan;
            g_entries = 0;
            for (int i = 1; i < count; ++i)
            {
                uint32_t handle = nodes[i * 4 + 3];
                if (!handle || (handle & 1))
                    continue;
                ++g_entries;
                Entry now{};
                bool read = Read(handle, now);
                auto it = g_known.find(handle);
                bool known = it != g_known.end();
                bool same = known && read && now.table == it->second.table && now.owner == it->second.owner &&
                    now.type == it->second.type;
                if (same)
                {
                    it->second.seen = g_scan;
                    continue;
                }
                now.since = now.seen = g_scan;
                if (read && Good(now))
                {
                    Name(now);   // new, or the memory was used again for another object
                    g_known[handle] = now;
                    continue;
                }
                bool said = known && it->second.table == 0;
                if (!said && ++g_bad <= 40)
                {
                    if (known)
                        Say("went bad, it was", i, handle, it->second);
                    Say(read ? "bad, it reads" : "bad, unreadable", i, handle, now);
                }
                now.table = 0;   // said once
                g_known[handle] = now;
            }
            for (auto it = g_known.begin(); it != g_known.end();)
                it = it->second.seen != g_scan ? g_known.erase(it) : std::next(it);
            if (!g_said)
                LOG_INFO("Physics: watching %u entries of %d", g_entries, count);
            g_said = true;
        }

        void __fastcall PathUpdate(void* paths)
        {
            if (g_on)
            {
                PhysicsListRead hold;
                Scan();
            }
            reinterpret_cast<void(__fastcall*)(void*)>(g_pathUpdate)(paths);
        }
    }

    void LabPhysicsWatch(bool on)
    {
        if (on && !g_pathUpdate)
            HookCall(kPathUpdateCall, reinterpret_cast<const void*>(&PathUpdate), g_pathUpdate);
        g_on = on && g_pathUpdate;
        g_said = false;
        g_known.clear();
    }

    std::string LabPhysics()
    {
        return "physwatch=" + std::to_string(g_on ? 1 : 0) + " scans=" + std::to_string(g_scan) + " entries=" +
            std::to_string(g_entries) + " bad=" + std::to_string(g_bad);
    }

    // Whether an object's moving bodies can rest on what doesn't move: for each, how many still boxes in the list it
    // overlaps, how many still bodies it is paired with for contact, and how many of those pairs have contact points.
    // A body that overlaps the ground without a pair falls through it, though rays find the ground.
    std::string LabPairs(uint32_t ref)
    {
        const uint32_t* nodes;
        int count, own = 0;
        if (!Nodes(nodes, count))
            return "no physics world";
        PhysicsListRead hold;
        char* havok = *reinterpret_cast<char**>(reinterpret_cast<char*(__cdecl*)()>(layout::kOutdoorHavokWorld)() + layout::kHavokObject);
        const char* fixed = *reinterpret_cast<char* const*>(havok + layout::kHkWorldFixedIsland);
        constexpr uint32_t kIsland = 0xCC, kMotion = 0xE8, kEntries = 0x50, kContacts = 2;
        auto island = [&](uint32_t object) { return *reinterpret_cast<const char* const*>(object + kIsland); };
        std::string out;
        for (int i = 1; i < count && own < 24; ++i)
        {
            Entry e{};
            const uint32_t handle = nodes[i * 4 + 3];
            if (!handle || (handle & 1) || !Read(handle, e) || !Good(e) || e.type != 1)
                continue;
            Name(e);
            if (e.ref != ref)
                continue;
            ++own;
            const auto* a = reinterpret_cast<const uint16_t*>(nodes + i * 4);
            int boxes = 0, pairs = 0, touching = 0;
            for (int j = 1; j < count; ++j)
            {
                const uint32_t other = nodes[j * 4 + 3];
                Entry o{};
                const auto* b = reinterpret_cast<const uint16_t*>(nodes + j * 4);
                if (j == i || !other || (other & 1) || a[0] > b[2] || b[0] > a[2] || a[1] > b[3] || b[1] > a[3] ||
                    a[4] > b[5] || b[4] > a[5] || !Read(other, o) || !Good(o) || o.type != 1)
                    continue;
                boxes += island(o.object) == fixed;
            }
            const char* entries = *reinterpret_cast<char* const*>(e.object + kObjectCollidable + kEntries);
            const int n = *reinterpret_cast<const int*>(e.object + kObjectCollidable + kEntries + 4);
            for (int k = 0; entries && k < n && k < 4096; ++k)
            {
                const char* agent = *reinterpret_cast<char* const*>(entries + k * 8);
                const uint32_t partner = *reinterpret_cast<const uint32_t*>(entries + k * 8 + 4) - kObjectCollidable;
                if (island(partner) != fixed)
                    continue;
                ++pairs;
                touching += static_cast<uint8_t>(agent[kContacts]) != 0;
            }
            const auto* at = reinterpret_cast<const float*>(e.object + layout::kHkBodyPosition);
            char text[160];
            snprintf(text, sizeof(text), "%sz=%.0f layer=%u motion=%u %s boxes=%d pairs=%d touching=%d", own > 1 ? " | " : "",
                at[2] * 7, *reinterpret_cast<const uint32_t*>(e.object + 0x2C) & 0x7F,
                static_cast<uint8_t>(*reinterpret_cast<const char*>(e.object + kMotion)),
                !island(e.object) ? "none" : island(e.object) == fixed ? "still" : "moving", boxes, pairs, touching);
            out += text;
        }
        return own ? out : "no bodies";
    }

    // Who sets a character down somewhere else: a processor breakpoint on writes to its x, on every thread. A write that
    // moves it more than two cells is kept with the return addresses on the stack.
    namespace
    {
        struct Jump { uint32_t eip, thread; float from, to; uint32_t stack[40]; };
        Jump g_jumps[8];
        volatile LONG g_jumpCount = 0;
        const float* g_jumpX = nullptr;
        float g_jumpWas = 0;
        PVOID g_jumpHandler = nullptr;

        LONG CALLBACK OnJumpWrite(EXCEPTION_POINTERS* e)
        {
            if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(e->ContextRecord->Dr6 & 1) || !g_jumpX)
                return EXCEPTION_CONTINUE_SEARCH;
            e->ContextRecord->Dr6 = 0;
            const float to = *g_jumpX, from = g_jumpWas;
            g_jumpWas = to;
            if (to - from < 8192 && from - to < 8192)
                return EXCEPTION_CONTINUE_EXECUTION;
            const LONG n = InterlockedIncrement(&g_jumpCount) - 1;
            if (n >= 8)
                return EXCEPTION_CONTINUE_EXECUTION;
            Jump& j = g_jumps[n];
            j = {e->ContextRecord->Eip, GetCurrentThreadId(), from, to, {}};
            const auto* sp = reinterpret_cast<const uint32_t*>(e->ContextRecord->Esp);
            const auto* top = reinterpret_cast<const uint32_t*>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
            for (int found = 0; sp < top && found < 40; ++sp)
                if (*sp > 0x401010 && *sp < 0x00FDF000)
                {
                    const auto* code = reinterpret_cast<const uint8_t*>(*sp);
                    if (code[-5] == 0xE8 || code[-2] == 0xFF || code[-3] == 0xFF || code[-6] == 0xFF)
                        j.stack[found++] = *sp;
                }
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        DWORD WINAPI ArmJumps(LPVOID)
        {
            HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 t = {sizeof(t)};
            for (BOOL more = Thread32First(all, &t); more; more = Thread32Next(all, &t))
            {
                if (t.th32OwnerProcessID != GetCurrentProcessId() || t.th32ThreadID == GetCurrentThreadId())
                    continue;
                HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, t.th32ThreadID);
                if (!h)
                    continue;
                SuspendThread(h);
                CONTEXT c = {};
                c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(h, &c))
                {
                    c.Dr0 = reinterpret_cast<uintptr_t>(g_jumpX);
                    c.Dr7 = g_jumpX ? 1u | (1u << 16) | (3u << 18) : 0;
                    SetThreadContext(h, &c);
                }
                ResumeThread(h);
                CloseHandle(h);
            }
            CloseHandle(all);
            return 0;
        }
    }

    std::string LabJumps(uint32_t ref)
    {
        TESObjectREFR* a = ref ? LookupRef(ref) : nullptr;
        if (ref && !a)
            return "no such character";
        if (a)
        {
            if (!g_jumpHandler)
                g_jumpHandler = AddVectoredExceptionHandler(1, OnJumpWrite);
            g_jumpCount = 0;
            g_jumpWas = a->posX;
            g_jumpX = &a->posX;
            if (HANDLE h = CreateThread(nullptr, 0, ArmJumps, nullptr, 0, nullptr))
            {
                WaitForSingleObject(h, 3000);
                CloseHandle(h);
            }
            return "watching";
        }
        std::string out = std::to_string(g_jumpCount) + " jumps";
        for (LONG i = 0; i < g_jumpCount && i < 8; ++i)
        {
            char text[96];
            snprintf(text, sizeof(text), " | %.0f to %.0f at %08X, thread %u, from", g_jumps[i].from, g_jumps[i].to,
                g_jumps[i].eip, g_jumps[i].thread);
            out += text;
            for (uint32_t at : g_jumps[i].stack)
                if (at)
                {
                    snprintf(text, sizeof(text), " %06X", at);
                    out += text;
                }
        }
        return out;
    }
}
#endif
