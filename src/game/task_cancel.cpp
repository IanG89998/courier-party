// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/task_cancel.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

// BSTaskManager::CancelTask waits for a task the loading thread is on, then marks it cancelled and calls it. It counts
// on whoever asked to keep the task alive. A piece of distant land or distant buildings asks with the only reference it
// has, and the loading thread, as it finishes the task, hands the piece its model and drops that very reference
// (BGSTerrainChunk::OnLoadFinished and the same for BGSDistantObjectBlock). Then it lets go of its own, the task is
// freed, and CancelTask calls a freed task (FalloutNV.exe+4AD6B).
// So the task is held for as long as CancelTask is at it. Nothing else changes: it is freed right after instead.
namespace game
{
    namespace
    {
        constexpr uint32_t kTaskReferences = 0x08;

        using Cancel = void(__thiscall*)(void* manager, void* task, void* owner);
        using Release = void(__fastcall*)(void* task);

        uint8_t* g_cancel = nullptr;   // the game's own

        volatile long& References(void* task)
        {
            return *reinterpret_cast<volatile long*>(static_cast<uint8_t*>(task) + kTaskReferences);
        }

#ifdef NVCOOP_LAB
        constexpr uint32_t kTaskState = 0x0C;
        constexpr int32_t kQueued = 1, kReading = 3, kJustRead = 4;
        constexpr uintptr_t kDistantLand = 0x006F5000, kDistantLandEnd = 0x006FD000;

        std::atomic<bool> g_off{false}, g_late{false};
        std::atomic<uint32_t> g_distant{0}, g_reading{0}, g_lastHeld{0};

        // Counts a cancel by distant land; true if the loading thread is on the task
        bool Watch(void* task, uintptr_t caller)
        {
            if (caller < kDistantLand || caller >= kDistantLandEnd)
                return false;
            auto& state = *reinterpret_cast<volatile int32_t*>(static_cast<uint8_t*>(task) + kTaskState);
            ++g_distant;
            if (g_late)
                for (DWORD start = GetTickCount(); state <= kQueued && GetTickCount() - start < 500;)
                    Sleep(0);
            bool reading = state == kReading || state == kJustRead;
            g_reading += reading;
            return reading;
        }
#endif

        void __fastcall CancelHeld(void* manager, void*, void* task, void* owner)
        {
            auto cancel = reinterpret_cast<Cancel>(g_cancel);
#ifdef NVCOOP_LAB
            bool reading = Watch(task, reinterpret_cast<uintptr_t>(_ReturnAddress()));
            if (g_off)
                return cancel(manager, task, owner);
#endif
            InterlockedIncrement(&References(task));
            cancel(manager, task, owner);
#ifdef NVCOOP_LAB
            g_lastHeld += reading && References(task) == 1;   // without ours it would have been freed by now
#endif
            reinterpret_cast<Release>(addr::kReleaseTask)(task);
        }
    }

    void FixTaskCancel()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        // push ebp; mov ebp, esp; sub esp, <its locals>
        static const uint8_t kStart[5] = {0x55, 0x8B, 0xEC, 0x83, 0xEC};
        uint8_t start[6];
        std::memcpy(start, reinterpret_cast<const void*>(addr::kCancelTask), sizeof(start));
        if (std::memcmp(start, kStart, sizeof(kStart)) == 0)
            HookStart(addr::kCancelTask, start, sizeof(start), reinterpret_cast<const void*>(&CancelHeld), g_cancel);
        if (g_cancel)
            LOG_INFO("Loading: a task being cancelled is kept until that is done (%08X)", static_cast<uint32_t>(addr::kCancelTask));
        else
            LOG_WARN("Loading: the game's code isn't as expected at %08X; left alone, so changing distant land can "
                "still crash the game", static_cast<uint32_t>(addr::kCancelTask));
    }

#ifdef NVCOOP_LAB
    void LabCancelHold(bool fixed) { g_off = !fixed; }
    void LabCancelLate(bool late) { g_late = late; }

    std::string LabCancels()
    {
        return "cancelhold=" + std::to_string(g_off ? 0 : 1) + " late=" + std::to_string(g_late ? 1 : 0) + " distant=" +
            std::to_string(g_distant) + " beingread=" + std::to_string(g_reading) + " lastheld=" + std::to_string(g_lastHeld);
    }
#endif
}
