// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/attach_lock.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"
#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <atomic>

// When an object's model has loaded, the game (QueuedReference::Attach) locks the object's cell, puts the model in the
// world (TES::AttachModel), asks the object for its cell again and lets that one go. JIP LN NVSE has its own version of
// Attach, which does the same. Putting a character in the world can move it to another cell, the one it stands in. Then
// the first cell stays locked by the main thread for good and the other is let go without having been taken: the next AI
// thread that looks through the first cell waits for ever, the main thread waits for that one, and the game stands
// still. It happened to the host on nearly every arrival beside a friend who had been far away.
// Here the lock goes along with the object, so what Attach lets go of afterwards is what is held.
namespace game
{
    namespace
    {
        using AttachFn = void(__thiscall*)(void* tes, TESObjectREFR* ref, void* cell, void* task, bool moved);
        using CellFn = void(__thiscall*)(void* cell);
        AttachFn g_attach = nullptr;   // the game's own
        std::atomic<uint32_t> g_moved{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        bool HeldByUs(const void* cell)
        {
            return *reinterpret_cast<const volatile DWORD*>(static_cast<const char*>(cell) + layout::kCellLock) ==
                GetCurrentThreadId();
        }

        void __fastcall Attach(void* tes, void*, TESObjectREFR* ref, void* cell, void* task, bool moved)
        {
            // only a loaded model's task holds the cell; the game's other callers pass no task and lock nothing
            const bool held = ref && cell && task && ref->parentCell == cell && HeldByUs(cell);
            g_attach(tes, ref, cell, task, moved);
            if (!held || ref->parentCell == cell)
                return;
            void* now = ref->parentCell;
            uint32_t n = ++g_moved;
            if (n <= 10 || n % 1000 == 0)
                LOG_INFO("Models: %08X went from cell %08X to %08X as its model was put in the world; the lock goes along "
                    "(%u so far)", ref->refID, static_cast<TESForm*>(cell)->refID,
                    now ? static_cast<TESForm*>(now)->refID : 0, n);
#ifdef NVCOOP_LAB
            if (g_off)
                return;
#endif
            reinterpret_cast<CellFn>(addr::kCellRefLockLeave)(cell);
            if (now)   // without a cell Attach lets nothing go
                reinterpret_cast<CellFn>(addr::kCellRefLockEnter)(now);
        }
    }

    void GuardAttachCellLock()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x50};
        HookStart(addr::kTesAttachModel, kStart, sizeof(kStart),
            reinterpret_cast<const void*>(&Attach), g_attach);
        if (g_attach)
            LOG_INFO("Models: an object that changes cell as its model is put in the world doesn't leave its cell locked");
        else
            LOG_WARN("Models: the game's code at %08X isn't as expected; left alone, so an object that changes cell as its "
                "model is put in the world can still stop the game", static_cast<uint32_t>(addr::kTesAttachModel));
    }

#ifdef NVCOOP_LAB
    void LabAttachCellLock(bool on) { g_off = !on; }

    std::string LabAttachCellLock()
    {
        return "guard=" + std::to_string(g_attach && !g_off) + " moved=" + std::to_string(g_moved.load());
    }
#endif
}
