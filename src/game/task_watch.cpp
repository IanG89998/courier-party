// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/task_watch.h"

#ifdef NVCOOP_LAB
#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

#pragma optimize("y", off)   // keep the frame pointer: Callers walks the frames

// Tests only. The model loader lists the load task of each object it is loading. A game crashed because the list still
// had a task that was already freed (FalloutNV.exe+4DD9D). The list holds a reference to each task in it, so something
// let go of that task once too often. This notes who lets go of such tasks, and when the last reference goes while the
// list still has the task, it says so and writes down everyone who let go of it. It changes nothing.
namespace game
{
    namespace
    {
        constexpr uintptr_t kModelLoader = 0x011C3B3C;
        constexpr uint32_t kQueuedReferences = 0x08, kMapLockOwner = 0x20;
        constexpr uint32_t kReferences = 0x08, kState = 0x0C, kObject = 0x28;
        constexpr uint32_t kFormType = 0x04, kFormId = 0x0C;
        constexpr uint8_t kFirstReference = 0x3A, kLastReference = 0x3C;

        using Release = void(__fastcall*)(void* task);
        using GetAt = bool(__thiscall*)(void* map, void* object, void** task);

        struct Note
        {
            uint32_t task, object, table, thread, tick;
            int32_t count, state;
            uint32_t callers[5];
        };
        constexpr uint32_t kNotes = 1 << 16;

        Release g_release = nullptr;
        std::atomic<bool> g_on{false};
        std::atomic<uint32_t> g_next{0}, g_last{0}, g_skipped{0}, g_early{0};
        Note g_notes[kNotes];

        // The object a load task is for, or null when this isn't such a task
        uint8_t* Object(const uint8_t* task)
        {
            __try
            {
                auto* object = *reinterpret_cast<uint8_t* const*>(task + kObject);
                if (reinterpret_cast<uintptr_t>(object) < 0x10000 || (reinterpret_cast<uintptr_t>(object) & 3))
                    return nullptr;
                uint32_t table = *reinterpret_cast<const uint32_t*>(object);
                uint8_t type = object[kFormType];
                bool form = table >= 0x01000000 && table < 0x01200000;
                return form && type >= kFirstReference && type <= kLastReference ? object : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void Callers(const uint32_t* frame, uint32_t (&out)[5])
        {
            __try
            {
                for (uint32_t& caller : out)
                {
                    caller = frame[1];
                    auto* next = reinterpret_cast<const uint32_t*>(frame[0]);
                    if (next <= frame || next > frame + 0x4000)
                        return;
                    frame = next;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // Does the loader's list still have this task for this object? Leaves the list alone if another thread is at it.
        bool Listed(uint8_t* task, uint8_t* object)
        {
            __try
            {
                auto* loader = *reinterpret_cast<uint8_t**>(kModelLoader);
                auto* map = loader ? *reinterpret_cast<uint8_t**>(loader + kQueuedReferences) : nullptr;
                if (!map)
                    return false;
                uint32_t owner = *reinterpret_cast<volatile uint32_t*>(map + kMapLockOwner);
                if (owner && owner != GetCurrentThreadId())
                {
                    ++g_skipped;
                    return false;
                }
                void* found = nullptr;
                (*reinterpret_cast<GetAt**>(map))[2](map, object, &found);
                if (!found)
                    return false;
                if (found == task)
                {
                    InterlockedDecrement(reinterpret_cast<volatile long*>(task + kReferences));   // the lookup's own
                    return true;
                }
                g_release(found);
                return false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void Tell(const Note& n)
        {
            LOG_WARN("Tasks:   %u ms, thread %u, count %d, state %d, from %08X %08X %08X %08X %08X", n.tick, n.thread,
                n.count, n.state, n.callers[0], n.callers[1], n.callers[2], n.callers[3], n.callers[4]);
        }

        void __fastcall Released(uint8_t* task)
        {
            uint8_t* object = g_on ? Object(task) : nullptr;
            if (object)
            {
                Note n{};
                n.task = reinterpret_cast<uint32_t>(task);
                n.object = *reinterpret_cast<const uint32_t*>(object + kFormId);
                n.table = *reinterpret_cast<const uint32_t*>(task);
                n.thread = GetCurrentThreadId();
                n.tick = GetTickCount();
                n.count = *reinterpret_cast<volatile int32_t*>(task + kReferences);
                n.state = *reinterpret_cast<volatile int32_t*>(task + kState);
                const uint32_t* frame;
                __asm mov frame, ebp
                Callers(frame, n.callers);
                uint32_t mine = g_next++;
                g_notes[mine % kNotes] = n;
                if (n.count <= 1)
                {
                    ++g_last;
                    if (Listed(task, object) && ++g_early <= 20)
                    {
                        LOG_WARN("Tasks: the last reference to %08X goes, but the loader still lists it: for %08X, "
                            "table %08X. Who let go of it:", n.task, n.object, n.table);
                        for (uint32_t back = min(mine, kNotes - 1); back > 0; --back)
                        {
                            const Note& old = g_notes[(mine - back) % kNotes];
                            if (old.task == n.task && old.object == n.object)
                                Tell(old);
                        }
                        Tell(n);
                    }
                }
            }
            g_release(task);
        }
    }

    void LabTaskWatch(bool on)
    {
        // push ebp; mov ebp, esp; sub esp, 14h
        static const uint8_t kStart[6] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14};
        if (on && !g_release)
            HookStart(addr::kReleaseTask, kStart, sizeof(kStart),
                reinterpret_cast<const void*>(&Released), g_release);
        g_on = on && g_release;
    }

    std::string LabTasks()
    {
        return "taskwatch=" + std::to_string(g_on ? 1 : 0) + " letgo=" + std::to_string(g_next) + " last=" +
            std::to_string(g_last) + " skipped=" + std::to_string(g_skipped) + " early=" + std::to_string(g_early);
    }
}
#endif
