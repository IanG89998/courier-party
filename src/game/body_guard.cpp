// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/body_guard.h"

#include "game/addresses.h"
#include "game/hook_code.h"
#include "log.h"

#include <atomic>
#include <cstdint>
#include <cstring>

// When an NPC is unloaded, the game puts its animations, its body (the list of what it wears, with plain pointers to the
// models) and its model in lists to delete later: a few a frame, and never a model while an animation or a body waits.
// GarbageCollector::ClearAll empties the lists at once, for one at the end of each jump of the player. It deletes the
// animations and bodies only if the model loader isn't busy in another thread at that moment, but lets go of the models
// either way. The next frame then deletes the bodies, whose models are gone (crashes at FalloutNV.exe+B6CF9). Here the
// models stay in their list as well when animations or bodies do, by the way out the game itself has there. The next
// frames delete all of them in the right order.
namespace game
{
    namespace
    {
        using IsHeldFn = bool(__cdecl*)(int lists);
        IsHeldFn g_isHeld = nullptr;   // the game's own: is this list being changed right now
        std::atomic<uint32_t> g_kept{0};
#ifdef NVCOOP_LAB
        using TryLoaderFn = bool(__thiscall*)(void* loader);
        TryLoaderFn g_tryLoader = nullptr;
        std::atomic<bool> g_off{false}, g_busy{false};
        std::atomic<uint32_t> g_wasBusy{0}, g_early{0};
#endif

        uint32_t Count(uintptr_t list) { return *reinterpret_cast<const uint16_t*>(list + layout::kGarbageListCount); }

        // Asked by ClearAll, which holds the lists' lock, after its turn at the animations and bodies: both lists are
        // empty then, unless it left them
        bool __cdecl KeepModels(int lists)
        {
            if (g_isHeld(lists))
                return true;
            const uint32_t animations = Count(layout::kGarbageAnimations), bodies = Count(layout::kGarbageBodies);
            const uint32_t models = Count(layout::kGarbageModels);
            if ((!animations && !bodies) || !models)
                return false;
#ifdef NVCOOP_LAB
            if (g_off)
            {
                ++g_early;
                LOG_INFO("Models: %u let go of before %u bodies and %u animations", models, bodies, animations);
                return false;
            }
#endif
            const uint32_t n = ++g_kept;
            if (n <= 5 || n % 100 == 0)
                LOG_INFO("Models: %u of NPCs left behind stay until their %u bodies and %u animations are deleted (%u times "
                    "so far)", models, bodies, animations, n);
            return true;
        }

#ifdef NVCOOP_LAB
        bool __fastcall TryLoader(void* loader)
        {
            if (g_busy && Count(layout::kGarbageBodies) && Count(layout::kGarbageModels) && g_busy.exchange(false))
            {
                ++g_wasBusy;
                return false;
            }
            return g_tryLoader(loader);
        }
#endif

        bool Calls(uintptr_t site, uintptr_t function)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const void*>(site + 1), 4);
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == function;
        }
    }

    void GuardLeftBodies()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        // push 2 (the models' list); call; add esp, 4; movzx ecx, al; test ecx, ecx; jne past the models
        static const uint8_t kAfter[] = {0x83, 0xC4, 0x04, 0x0F, 0xB6, 0xC8, 0x85, 0xC9, 0x75};
        const uintptr_t site = layout::kClearAllAsksModels;
        const auto* code = reinterpret_cast<const uint8_t*>(site);
        if (code[-2] == 0x6A && code[-1] == 0x02 && Calls(site, layout::kGarbageListHeld) &&
            std::memcmp(code + 5, kAfter, sizeof(kAfter)) == 0 &&
            HookCall(site, reinterpret_cast<const void*>(&KeepModels), g_isHeld))
            LOG_INFO("Models: those of NPCs left behind go after the bodies that use them");
        else
            LOG_WARN("Models: the game's code at %08X isn't as expected, so a jump can still crash the game when it cleans up "
                "the NPCs left behind", static_cast<uint32_t>(site));
#ifdef NVCOOP_LAB
        if (!Calls(layout::kClearAllLocksBodies, layout::kModelLoaderTryLock) ||
            !HookCall(layout::kClearAllLocksBodies, reinterpret_cast<const void*>(&TryLoader), g_tryLoader))
            LOG_WARN("Lab: the model loader can't be made busy for the bodies");
#endif
    }

#ifdef NVCOOP_LAB
    void LabBodyGuard(bool on) { g_off = !on; }
    void LabLoaderBusy() { g_busy = true; }

    std::string LabBodies()
    {
        return "bodyguard=" + std::to_string(g_isHeld && !g_off) + " waiting=" + std::to_string(g_busy.load()) +
            " busy=" + std::to_string(g_wasBusy.load()) + " kept=" + std::to_string(g_kept.load()) +
            " early=" + std::to_string(g_early.load()) + " bodies=" + std::to_string(Count(layout::kGarbageBodies)) +
            " models=" + std::to_string(Count(layout::kGarbageModels));
    }
#endif
}
