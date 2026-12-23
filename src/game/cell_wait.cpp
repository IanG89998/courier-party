// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/cell_wait.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

// Crossing into another cell, the main thread finishes the cells that were read ahead, cancels those not begun and
// waits for one the loading thread is still reading (TES::UpdateCurrentGridCell, ExteriorCellLoader::WaitForTasks).
// A task goes from 3 (being read) through 4 (just read, for an instant) to 5 (done), and only the main thread takes it
// on from 5. The game's wait lasts while the task is at 3 or 5: unless it happens to look during that instant, it waits
// for itself and the game never comes back. BSTaskManager::CancelTask waits at 3 and 4, and what follows this wait is
// there for a task at 5, so 4 must have been meant. This waits at 3 and 4; the game then finishes the cell itself.
namespace game
{
    namespace
    {
        constexpr uint32_t kTaskState = 0x0C;
        constexpr int32_t kReading = 3, kJustRead = 4, kDone = 5;

        using Wait = void(__thiscall*)(void* manager, void* task);

#ifdef NVCOOP_LAB
        bool g_off = false;
        uint32_t g_waits = 0, g_doneAfter = 0;   // main thread only
#endif

        int32_t State(void* task)
        {
            return *reinterpret_cast<volatile int32_t*>(static_cast<uint8_t*>(task) + kTaskState);
        }

        void __fastcall WaitForCell(void* manager, void*, void* task)
        {
#ifdef NVCOOP_LAB
            bool waited = State(task) == kReading;
            g_waits += waited;
            if (g_off)
                return reinterpret_cast<Wait>(addr::kWaitForTask)(manager, task);
#else
            (void)manager;
#endif
            for (int32_t state = State(task); state == kReading || state == kJustRead; state = State(task))
                Sleep(0);
#ifdef NVCOOP_LAB
            g_doneAfter += waited && State(task) == kDone;
#endif
        }

        bool Calls(uintptr_t site, uintptr_t target)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(site) + 1, sizeof(rel));
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == target;
        }

        // Cells ahead of the player are built on the loading thread (ExteriorCellLoader::LoadCellData). Building a cell
        // (TESObjectCELL::Load3D) puts the saved changes of what is in it in one list of the save game, then goes over
        // that whole list and frees it (BGSSaveLoadGame::InitForms), without a lock. The game never builds one on the
        // main thread meanwhile: it cancels those loads or waits for them. We attach far cells at any moment, and one
        // thread freed what the other was reading (+44931A, just after the host loaded a save). So only one at a time
        struct Lock
        {
            CRITICAL_SECTION section;
            Lock() { InitializeCriticalSection(&section); }
        } g_building;
        bool g_guarded = false;   // the loading thread takes the lock too
        // The main thread could wait for the loading thread while it builds; then this ends it
        constexpr DWORD kLongestHold = 3000;

        using LoadCellData = void(__thiscall*)(void* loader, void* data);

#ifdef NVCOOP_LAB
        bool g_unlocked = false, g_meet = false, g_stall = false;
        std::atomic<int> g_ours{0}, g_theirs{0};   // cells being built now, by us and by the loading thread
        std::atomic<uint32_t> g_loads{0}, g_both{0}, g_putOff{0}, g_held{0}, g_gaveUp{0};
#endif

        void __fastcall LoadCellDataHook(void* loader, void*, void* data)
        {
            const DWORD began = GetTickCount();
#ifdef NVCOOP_LAB
            ++g_loads;
            while (g_meet && !g_ours && GetTickCount() - began < 700)
                Sleep(0);
            const bool lock = !g_unlocked;
            g_held += lock && g_ours;
#else
            const bool lock = true;
#endif
            bool held = false;
            while (lock && !(held = TryEnterCriticalSection(&g_building.section)) && GetTickCount() - began < kLongestHold)
                Sleep(1);
            if (lock && !held)
                LOG_WARN("Cells: the game's loading thread waited %lu ms for a far cell and goes on", kLongestHold);
#ifdef NVCOOP_LAB
            g_gaveUp += lock && !held;
            ++g_theirs;
            g_both += g_ours > 0;
#endif
            reinterpret_cast<LoadCellData>(addr::kLoadCellData)(loader, data);
#ifdef NVCOOP_LAB
            --g_theirs;
#endif
            if (held)
                LeaveCriticalSection(&g_building.section);
        }
    }

    NoCellLoads::NoCellLoads() : m_ok(true), m_held(false)
    {
        bool lock = g_guarded;
#ifdef NVCOOP_LAB
        lock = lock && !g_unlocked;
#endif
        if (lock)
            m_ok = m_held = TryEnterCriticalSection(&g_building.section) != FALSE;
#ifdef NVCOOP_LAB
        g_putOff += !m_ok;
        if (m_ok)
        {
            g_both += g_theirs > 0;
            ++g_ours;
            // the worst case: we hold it and wait for the loading thread. Its wait must end by itself
            if (g_stall && m_held)
            {
                const uint32_t before = g_gaveUp;
                const DWORD began = GetTickCount();
                while ((g_gaveUp == before || g_theirs > 0) && GetTickCount() - began < 2 * kLongestHold)
                    Sleep(1);
                if (g_gaveUp != before)
                    LOG_INFO("Cells: held for %lu ms, until the loading thread had gone on without it (lab)",
                        GetTickCount() - began);
            }
        }
#endif
    }

    NoCellLoads::~NoCellLoads()
    {
#ifdef NVCOOP_LAB
        if (m_ok)
            --g_ours;
#endif
        if (m_held)
            LeaveCriticalSection(&g_building.section);
    }

    void FixCellWait()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        if (Calls(addr::kLoadCellDataCall, addr::kLoadCellData))
            g_guarded = HookCall(addr::kLoadCellDataCall, reinterpret_cast<const void*>(&LoadCellDataHook)) != 0;
        if (g_guarded)
            LOG_INFO("Cells: the game's loading thread and our far cells take turns (%08X)",
                static_cast<uint32_t>(addr::kLoadCellDataCall));
        else
            LOG_WARN("Cells: the game's code isn't as expected at %08X; left alone, so a far cell attached while the game "
                "reads one ahead can crash it", static_cast<uint32_t>(addr::kLoadCellDataCall));
        if (!Calls(addr::kCellWaitCall, addr::kWaitForTask))
            LOG_WARN("Cells: the game's code isn't as expected at %08X; left alone, so crossing into another cell can "
                "still freeze the game", static_cast<uint32_t>(addr::kCellWaitCall));
        else if (HookCall(addr::kCellWaitCall, reinterpret_cast<const void*>(&WaitForCell)))
            LOG_INFO("Cells: the game's wait for a cell being read ends when the cell is read (%08X)",
                static_cast<uint32_t>(addr::kCellWaitCall));
        else
            LOG_WARN("Cells: couldn't change the game's code at %08X", static_cast<uint32_t>(addr::kCellWaitCall));
    }

#ifdef NVCOOP_LAB
    void LabCellWait(bool fixed) { g_off = !fixed; }

    std::string LabCellWaits()
    {
        return "cellwait=" + std::to_string(g_off ? 0 : 1) + " waits=" + std::to_string(g_waits) + " doneafter=" +
            std::to_string(g_doneAfter);
    }

    void LabCellLoads(bool guarded, bool meet, bool stall)
    {
        g_stall = stall;
        g_unlocked = !guarded;
        g_meet = meet;
    }

    std::string LabCellLoadsText()
    {
        return "cellloads=" + std::to_string(g_guarded && !g_unlocked) + " loads=" + std::to_string(g_loads) + " both=" +
            std::to_string(g_both) + " putoff=" + std::to_string(g_putOff) + " held=" + std::to_string(g_held) +
            " gaveup=" + std::to_string(g_gaveUp);
    }
#endif
}
