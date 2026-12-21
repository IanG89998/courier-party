// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/reload_guard.h"

#include "game/addresses.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <windows.h>

#include <atomic>
#include <cstring>

// An actor in a looped reload (shells one at a time) whose weapon entry has no weapon crashed the host's game in
// TESObjectWEAP::GetReloadAnim (FalloutNV.exe+11E2EA). Actor::PickAnimations checks the weapon everywhere else; here
// it doesn't. Runs on the game's AI threads.
namespace game
{
    namespace
    {
        constexpr uint32_t kToldAtMost = 20;
        // the call site and the game's way out, byte for byte, so another version or plugin is left alone
        constexpr uint8_t kSiteBytes[] = {0x6A, 0x02, 0x8B, 0x4D, 0xAC, 0xE8};
        constexpr uint8_t kAfterBytes[] = {0x0F, 0xB6, 0xD0, 0x52, 0x8B, 0x4D, 0xC8, 0xE8};
        constexpr uint8_t kEndBytes[] = {0xC7, 0x45, 0xD4, 0xFF, 0xFF, 0xFF, 0xFF, 0x6A, 0x00, 0x6A, 0xFF, 0x8B,
            0x8D, 0xF4, 0xFE, 0xFF, 0xFF, 0xE8};

        uintptr_t g_next = 0;
        uintptr_t g_end = addr::kReloadLoopEnd;
        std::atomic<uint32_t> g_count{0};

        void __cdecl NoWeapon(TESObjectREFR* actor)
        {
            uint32_t n = ++g_count;
            if (n > kToldAtMost)
                return;
            TESForm* base = actor ? actor->baseForm : nullptr;
            TESObjectCELL* cell = actor ? actor->parentCell : nullptr;
            LOG_WARN("Animation: %08X (base %08X, cell %08X) was reloading one round at a time with no weapon; its "
                "reload is ended (the game would have crashed)%s", actor ? actor->refID : 0, base ? base->refID : 0,
                cell ? cell->refID : 0, n == kToldAtMost ? "; not told again" : "");
        }

        // replaces the call to ItemChange::HasModEffectActive; ecx is the weapon entry, one argument on the stack.
        // Locals of Actor::PickAnimations, from its code: ebp-0x10C the actor, ebp-0x54 its weapon entry, ebp-0x38
        // that entry's weapon. With no weapon the entry is cleared too, so the rest of the frame sees none.
        __declspec(naked) void ModCheck()
        {
            __asm {
                cmp dword ptr [ebp - 0x38], 0
                je none
                jmp dword ptr [g_next]
            none:
                mov dword ptr [ebp - 0x54], 0
                push dword ptr [ebp - 0x10C]
                call NoWeapon
                add esp, 12   // NoWeapon's argument, our return address and the call's argument
                jmp dword ptr [g_end]
            }
        }
    }

    void GuardReloadWithoutWeapon()
    {
        if (g_next)
            return;
        auto* site = reinterpret_cast<uint8_t*>(addr::kReloadLoopModCheckCall);
        if (std::memcmp(site - 5, kSiteBytes, sizeof(kSiteBytes)) != 0 ||
            std::memcmp(site + 5, kAfterBytes, sizeof(kAfterBytes)) != 0 ||
            std::memcmp(reinterpret_cast<const void*>(addr::kReloadLoopEnd), kEndBytes, sizeof(kEndBytes)) != 0)
        {
            LOG_WARN("Animation: the game's looped reload code at %08X isn't as expected; left alone, so an NPC "
                "reloading with no weapon can still crash the game", static_cast<uint32_t>(addr::kReloadLoopModCheckCall));
            return;
        }
        uintptr_t target = addr::kReloadLoopModCheckCall + 5 + *reinterpret_cast<int32_t*>(site + 1);
        g_next = target;
        DWORD old;
        VirtualProtect(site + 1, 4, PAGE_EXECUTE_READWRITE, &old);
        *reinterpret_cast<int32_t*>(site + 1) =
            static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ModCheck) - (addr::kReloadLoopModCheckCall + 5));
        VirtualProtect(site + 1, 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
        LOG_INFO("Animation: a looped reload with no weapon is ended instead of crashing (%s mod check first)",
            target == addr::kItemHasModEffect ? "the game's" : "another plugin's");
    }

    uint32_t ReloadsWithoutWeapon() { return g_count.load(); }
}
