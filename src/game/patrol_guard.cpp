// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/patrol_guard.h"

#include "game/addresses.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <windows.h>

#include <atomic>
#include <cstring>

// An actor on a patrol whose patrol point is switched off loses that point: the game empties its patrol list but
// leaves it travelling to the next point. On arrival MiddleHighProcess::ProcessPatrolTravelingToNextRef uses the
// point with no null check (FalloutNV.exe+52B276). Our copies hit it: a Legion Mongrel patrols to its linked Recruit
// Legionary, and switching the levelled Legionary off for our copy of the host's left the dog with no point. Runs on
// the game's AI threads.
namespace game
{
    namespace
    {
        constexpr uint32_t kToldAtMost = 20;
        // mov ecx, [ebp-4] (the patrol point); mov edx, [ecx]; mov ecx, [ebp-4]: patched to a jump to ours
        constexpr uint8_t kSiteBytes[] = {0x8B, 0x4D, 0xFC, 0x8B, 0x11, 0x8B, 0x4D, 0xFC};
        constexpr uint8_t kJneBytes[] = {0x0F, 0x85};

        uintptr_t g_back = 0;
        uintptr_t g_out = 0;
        std::atomic<uint32_t> g_count{0};

        void __cdecl NoPatrolRef(TESObjectREFR* actor)
        {
            uint32_t n = ++g_count;
            if (n > kToldAtMost)
                return;
            TESForm* base = actor ? actor->baseForm : nullptr;
            TESObjectCELL* cell = actor ? actor->parentCell : nullptr;
            LOG_WARN("AI: %08X (base %08X, cell %08X) was travelling to a patrol point that is gone; skipped (the "
                "game would have crashed)%s", actor ? actor->refID : 0, base ? base->refID : 0, cell ? cell->refID : 0,
                n == kToldAtMost ? "; not told again" : "");
        }

        // ebp-4 the patrol point, ebp+8 the actor. No point: the game's own way out, the one it takes when the actor
        // hasn't arrived yet
        __declspec(naked) void PatrolPoint()
        {
            __asm {
                mov ecx, dword ptr [ebp - 4]
                test ecx, ecx
                je none
                mov edx, dword ptr [ecx]
                jmp dword ptr [g_back]
            none:
                push dword ptr [ebp + 8]
                call NoPatrolRef
                add esp, 4
                jmp dword ptr [g_out]
            }
        }
    }

    void GuardPatrolWithoutRef()
    {
        if (g_back)
            return;
        auto* site = reinterpret_cast<uint8_t*>(addr::kPatrolNextRefUse);
        auto* jne = reinterpret_cast<const uint8_t*>(addr::kPatrolNotThereYet);
        if (std::memcmp(site, kSiteBytes, sizeof(kSiteBytes)) != 0 || std::memcmp(jne, kJneBytes, sizeof(kJneBytes)) != 0)
        {
            LOG_WARN("AI: the game's patrol code at %08X isn't as expected; left alone, so an NPC whose patrol point is "
                "switched off can still crash the game", static_cast<uint32_t>(addr::kPatrolNextRefUse));
            return;
        }
        g_out = addr::kPatrolNotThereYet + 6 + *reinterpret_cast<const int32_t*>(jne + 2);
        g_back = addr::kPatrolNextRefUse + 5;
        DWORD old;
        VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);
        site[0] = 0xE9;
        *reinterpret_cast<int32_t*>(site + 1) =
            static_cast<int32_t>(reinterpret_cast<uintptr_t>(&PatrolPoint) - (addr::kPatrolNextRefUse + 5));
        VirtualProtect(site, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
        LOG_INFO("AI: an NPC travelling to a patrol point that is gone stops there instead of crashing (way out %08X)",
            static_cast<uint32_t>(g_out));
    }

    uint32_t PatrolsWithoutRef() { return g_count.load(); }
}
