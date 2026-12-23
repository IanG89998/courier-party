// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/move_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>
#include <cstring>

// MobileObject::Move gets the actor's character controller (its body in the physics) once, and for most of its work
// asks first whether there is one. For an actor that sits or lies it doesn't: it calls the controller's MoveImmobile
// with none, and the game crashes (FalloutNV.exe+8A9600). An actor has none for a moment after it is resurrected, for
// one: the game gives it a new process, which had the controller. Without one that call is left out; the actor still
// moves with its animation, as a standing one without a controller does. Runs on the game's AI threads.
namespace game
{
    namespace
    {
        using MoveFn = void(__thiscall*)(void* controller, void* move, bool allowFalling);
        MoveFn g_immobile = nullptr;   // the game's own
        std::atomic<uint32_t> g_without{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        void __fastcall MoveImmobile(void* controller, void*, void* move, bool allowFalling)
        {
#ifdef NVCOOP_LAB
            if (g_off)
                return g_immobile(controller, move, allowFalling);
#endif
            if (controller)
                return g_immobile(controller, move, allowFalling);
            uint32_t n = ++g_without;
            if (n <= 5 || n % 10000 == 0)
                LOG_WARN("AI: an NPC that sits or lies had no body in the physics as it moved; that step is left out "
                    "(the game would have crashed; %u so far)", n);
        }
    }

    void GuardMoveWithoutController()
    {
        if (g_immobile)
            return;
        const auto* site = reinterpret_cast<const uint8_t*>(addr::kMoveImmobileCall);
        int32_t rel;
        std::memcpy(&rel, site + 1, 4);
        if (site[0] == 0xE8 && addr::kMoveImmobileCall + 5 + rel == addr::kMoveImmobile)
        {
            g_immobile = reinterpret_cast<MoveFn>(addr::kMoveImmobile);
            if (HookCall(addr::kMoveImmobileCall, reinterpret_cast<const void*>(&MoveImmobile)))
                return LOG_INFO("AI: an NPC that sits with no body in the physics is moved without it instead of "
                    "crashing (%08X)", static_cast<uint32_t>(addr::kMoveImmobileCall));
        }
        static bool s_told = false;
        if (!s_told)
            LOG_WARN("AI: the game's movement code at %08X isn't as expected; left alone, so an NPC that sits with no "
                "body in the physics can still crash the game", static_cast<uint32_t>(addr::kMoveImmobileCall));
        s_told = true;
    }

#ifdef NVCOOP_LAB
    void LabMoveGuard(bool on) { g_off = !on; }

    std::string LabMoves()
    {
        return "moveguard=" + std::to_string(g_immobile && !g_off) + " without=" + std::to_string(g_without.load());
    }

    std::string LabTakeController(TESObjectREFR* actor)
    {
        if (!actor || !IsActor(actor))
            return "no such actor here";
        bool had = reinterpret_cast<bool(__thiscall*)(TESObjectREFR*)>(addr::kRemoveCharController)(actor);
        return had ? "taken" : "it had none";
    }
#endif
}
