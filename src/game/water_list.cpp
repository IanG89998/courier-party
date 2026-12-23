// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/water_list.h"

#include "game/bounded_turn.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <utility>

// The game's water listener (TESWaterListener) keeps a list of the bodies in its physics world and goes through it at each
// physics step, on a thread of its own. Nothing keeps the main thread from freeing an entry meanwhile, and a friend's game
// crashed there once (FalloutNV.exe+A3CA9) on freed entries. That a change came in between is the likeliest cause, not a
// proven one: here the two wait for each other. Test builds also note who changes the list, and when.
// Each wait has an end (bounded_turn.h): the reader also waits for the game's own locks on its way (extra data and the
// scene are two), and the main thread may hold one of those while it changes the list. Without an end both could wait for good.
namespace game
{
    namespace
    {
        constexpr uintptr_t kTable = 0x0104E450, kTableEnd = 0x0104E4A0;   // TESWaterListener's functions
        constexpr uintptr_t kUpdate = 0x0062EE60, kAdded = 0x00C9A600, kRemoved = 0x0062E940, kRemovedBase = 0x00C9A5E0;

        using Change = void(__thiscall*)(void*, void*);
        using Update = void(__thiscall*)(void*, float);
        Change g_added = nullptr, g_removed = nullptr;
        Update g_update = nullptr;
        std::atomic<bool> g_lock{false};
        BoundedTurn g_turn{50};   // ms

#ifdef NVCOOP_LAB
        constexpr uint32_t kList = 0x0C;   // its first entry: the body, then the next entry
        constexpr uint32_t kMostEntries = 20000;

        struct Note
        {
            uint32_t listener, body, thread, tick;
            char what;
            bool during;
        };
        constexpr uint32_t kNotes = 256;
        Note g_notes[kNotes];

        std::atomic<bool> g_watch{false};
        std::atomic<uint32_t> g_next{0}, g_reads{0}, g_changes{0}, g_other{0}, g_same{0}, g_bad{0}, g_most{0};
        std::atomic<uint32_t> g_reader{0};
        std::atomic<void*> g_read{nullptr};
        std::atomic<uint32_t> g_clash{0}, g_threads[4] = {}, g_byThread[4] = {};   // who changes it; two at a time
        struct Changing
        {
            std::atomic<uint32_t> thread{0};
            std::atomic<void*> listener{nullptr};
        };
        Changing g_changing[4];

        void TellStack(const uint32_t* at);
        int ThreadSlot(uint32_t thread)
        {
            for (int i = 0; i < 4; ++i)
            {
                uint32_t none = 0;
                if (g_threads[i] == thread || g_threads[i].compare_exchange_strong(none, thread))
                    return i;
            }
            return 3;
        }

        // One change from its start to its end: does another thread change the same list meanwhile?
        struct ChangeSpan
        {
            int slot = -1;
            ChangeSpan(void* self, char what)
            {
                if (!g_watch)
                    return;
                uint32_t thread = GetCurrentThreadId();
                slot = ThreadSlot(thread);
                ++g_byThread[slot];
                g_changing[slot].listener = self;
                g_changing[slot].thread = thread;
                for (int i = 0; i < 4; ++i)
                    if (i != slot && g_changing[i].thread && g_changing[i].listener == self && ++g_clash <= 10)
                    {
                        LOG_WARN("Water: threads %u and %u change the list at the same time (%c)", thread,
                            g_changing[i].thread.load(), what);
                        uint32_t here;
                        TellStack(&here);
                    }
            }
            ~ChangeSpan() { if (slot >= 0) g_changing[slot].thread = 0; }
        };
        bool GameCode(uint32_t v) { return v >= 0x00401000 && v < 0x00FDF000; }

        // The return addresses still on the stack, newest first; some may be left over from earlier calls
        void TellStack(const uint32_t* at)
        {
            char line[400];
            int used = 0;
            __try
            {
                for (int i = 0, found = 0; i < 700 && found < 22; ++i)
                    if (GameCode(at[i]))
                    {
                        used += wsprintfA(line + used, " %X", at[i] - 0x00400000);
                        ++found;
                    }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            line[used] = 0;
            LOG_WARN("Water:   the game's code on the stack:%s", line);
        }

        void TellNotes(uint32_t last)
        {
            uint32_t next = g_next;
            for (uint32_t i = next > last ? next - last : 0; i < next; ++i)
            {
                const Note& n = g_notes[i % kNotes];
                LOG_WARN("Water:   %u ms, thread %u, %c body %08X, listener %08X%s", n.tick, n.thread, n.what, n.body,
                    n.listener, n.during ? ", while it was read" : "");
            }
        }

        void Seen(void* self, void* body, char what)
        {
            if (!g_watch)
                return;
            ++g_changes;
            uint32_t thread = GetCurrentThreadId(), reader = g_reader;
            bool during = reader && g_read == self;
            g_notes[g_next++ % kNotes] = {reinterpret_cast<uint32_t>(self), reinterpret_cast<uint32_t>(body), thread,
                GetTickCount(), what, during};
            if (!during)
                return;
            uint32_t times = reader == thread ? ++g_same : ++g_other;
            if (times <= 10)
            {
                LOG_WARN("Water: a body is %s while the list is read, by %s (thread %u, read by %u, time %u)",
                    what == '+' ? "added" : "removed", reader == thread ? "the reader itself" : "another thread", thread,
                    reader, times);
                uint32_t here;
                TellStack(&here);
            }
        }

        // Is an entry gone before the reading starts? Nothing else may change the list meanwhile for this to be right.
        void Check(uint8_t* self)
        {
            uint32_t entries = 0;
            uint32_t* entry = reinterpret_cast<uint32_t*>(self + kList);
            __try
            {
                for (; entry && *entry && entries < kMostEntries; ++entries)
                {
                    uint32_t table = *reinterpret_cast<uint32_t*>(*entry);
                    if (table < 0x01000000 || table > 0x01200000)
                        break;
                    entry = reinterpret_cast<uint32_t*>(entry[1]);
                }
                if (entry && *entry && ++g_bad <= 10)
                {
                    LOG_WARN("Water: entry %u of listener %p is no body before the reading starts (%08X). The last changes:",
                        entries, self, *entry);
                    TellNotes(40);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (++g_bad <= 10)
                {
                    LOG_WARN("Water: entry %u of listener %p can't be read before the reading starts. The last changes:",
                        entries, self);
                    TellNotes(40);
                }
            }
            if (entries > g_most)
                g_most = entries;
        }

        int Crashed()
        {
            LOG_ERROR("Water: the reading of the list crashed. The last changes:");
            TellNotes(60);
            return EXCEPTION_CONTINUE_SEARCH;
        }

        void Read(void* self, float seconds)
        {
            __try
            {
                g_update(self, seconds);
            }
            __except (Crashed())
            {
            }
        }

#endif

        struct Hold
        {
            bool held = g_lock && g_turn.Take();
            ~Hold() { if (held) g_turn.Give(); }
        };

        void __fastcall OnAdded(void* self, void*, void* body)
        {
            Hold hold;
#ifdef NVCOOP_LAB
            Seen(self, body, '+');
            ChangeSpan span(self, '+');
#endif
            g_added(self, body);
        }

        void __fastcall OnRemoved(void* self, void*, void* body)
        {
            Hold hold;
#ifdef NVCOOP_LAB
            Seen(self, body, '-');
            ChangeSpan span(self, '-');
#endif
            g_removed(self, body);
        }

        void __fastcall OnUpdate(void* self, void*, float seconds)
        {
            Hold hold;
#ifdef NVCOOP_LAB
            if (g_watch)
            {
                ++g_reads;
                Check(static_cast<uint8_t*>(self));
                g_read = self;
                g_reader = GetCurrentThreadId();
                Read(self, seconds);
                g_reader = 0;
                return;
            }
#endif
            g_update(self, seconds);
        }

        void Install()
        {
            static bool s_done = false;
            if (std::exchange(s_done, true))
                return;
            uintptr_t *added = nullptr, *removed = nullptr, *update = nullptr;
            for (uintptr_t at = kTable; at < kTableEnd; at += 4)
            {
                auto* slot = reinterpret_cast<uintptr_t*>(at);
                if (*slot == kUpdate)
                    update = slot;
                else if (*slot == kAdded)
                    added = slot;
                else if (*slot == kRemoved || *slot == kRemovedBase)
                    removed = slot;
            }
            if (!added || !removed || !update)
            {
                LOG_WARN("Water: the listener's functions aren't where they were expected; left as they are");
                return;
            }
            g_added = reinterpret_cast<Change>(*added);
            g_removed = reinterpret_cast<Change>(*removed);
            g_update = reinterpret_cast<Update>(*update);
            DWORD old;
            VirtualProtect(reinterpret_cast<void*>(kTable), kTableEnd - kTable, PAGE_READWRITE, &old);
            *added = reinterpret_cast<uintptr_t>(&OnAdded);
            *removed = reinterpret_cast<uintptr_t>(&OnRemoved);
            *update = reinterpret_cast<uintptr_t>(&OnUpdate);
            VirtualProtect(reinterpret_cast<void*>(kTable), kTableEnd - kTable, old, &old);
        }
    }

    void GuardWaterList()
    {
        Install();
        g_lock = g_update != nullptr;
        if (g_lock)
            LOG_INFO("Water: the list of bodies near water isn't changed while it is read");
    }

#ifdef NVCOOP_LAB
    void LabWaterWatch(bool on)
    {
        Install();
        g_watch = on && g_update;
    }

    void LabWaterLock(bool on)
    {
        Install();
        g_lock = on && g_update;
    }

    std::string LabWaterGuard()
    {
        return "waterguard=" + std::to_string(g_lock ? 1 : 0) + " used=" + std::to_string(g_turn.Taken()) + " waited=" +
            std::to_string(g_turn.Waited()) + " gave_up=" + std::to_string(g_turn.GaveUp());
    }

    std::string LabWater()
    {
        return "waterwatch=" + std::to_string(g_watch ? 1 : 0) + " lock=" + std::to_string(g_lock ? 1 : 0) + " reads=" +
            std::to_string(g_reads) + " changes=" + std::to_string(g_changes) + " by_other=" + std::to_string(g_other) +
            " by_reader=" + std::to_string(g_same) + " bad=" + std::to_string(g_bad) + " most=" + std::to_string(g_most) +
            " clash=" + std::to_string(g_clash) + " gave_up=" + std::to_string(g_turn.GaveUp()) +
            " by_thread=" + std::to_string(g_byThread[0]) + "/" +
            std::to_string(g_byThread[1]) + "/" + std::to_string(g_byThread[2]) + "/" + std::to_string(g_byThread[3]);
    }
#endif
}
