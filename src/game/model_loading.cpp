// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/model_loading.h"

#include "game/addresses.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

// The game makes an NPC's model on a thread of its own and dresses it there, item by item. When we take away the weapon
// it is putting on just then, it reads the weapon's number through an empty pointer and crashes (FalloutNV.exe+44E3AA,
// the friend's game, 2026-12-24: a body that had just been switched on was given what the host's holds). The model
// loader lists each object from the moment its model is asked for until the main thread has put it in place, or until
// it is called off. So nothing waits for a model that never comes.
namespace game
{
    namespace
    {
        constexpr uint32_t kQueuedReferences = 0x08;   // ModelLoader: the objects whose model is on the way
        using GetAt = bool(__thiscall*)(void* map, void* object, void** task);
        using Release = void(__fastcall*)(void* task);

        std::atomic<uint32_t> g_waits{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        bool Off() { return g_off; }
#else
        bool Off() { return false; }
#endif
    }

    bool ModelLoads(TESObjectREFR* ref)
    {
        if (!ref || ref == Player() || !IsActor(ref) || Is3DLoaded(ref))
            return false;
        auto* loader = *reinterpret_cast<char**>(addr::kModelLoader);
        void* map = loader ? *reinterpret_cast<void**>(loader + kQueuedReferences) : nullptr;
        if (!map)
            return false;
        void* task = nullptr;
        (*reinterpret_cast<GetAt**>(map))[2](map, ref, &task);
        if (!task)
            return false;
        reinterpret_cast<Release>(addr::kReleaseTask)(task);   // the lookup's own reference
        return true;
    }

    bool GearBusy(TESObjectREFR* ref)
    {
        if (InventoryBusy(ref))
            return true;
        if (Off() || !ModelLoads(ref))
            return false;
        ++g_waits;
        return true;
    }

#ifdef NVCOOP_LAB
    namespace
    {
        constexpr uintptr_t kAttachWeapon = 0x004AB750;   // BipedAnim::AttachBipedWeapon, on the loading thread too
        constexpr uintptr_t kLoadAndAttach = 0x004AEED0;  // BipedAnim::LoadAndAttachAddOn, called twice in there
        constexpr uint32_t kWeaponSlotItem = 0x7C;
        using AttachFn = void(__thiscall*)(char* biped, void* weapon, uint32_t mods);
        using LoadFn = void*(__cdecl*)(void* item, void* model, int slot, TESObjectREFR* wearer, void* node);

        AttachFn g_attach = nullptr;
        LoadFn g_load = nullptr;
        std::atomic<int> g_slow{0};
        std::atomic<uint32_t> g_slowed{0}, g_emptied{0};
        thread_local char* t_biped = nullptr;

        void __fastcall AttachWeapon(char* biped, void*, void* weapon, uint32_t mods)
        {
            char* before = t_biped;
            t_biped = biped;
            g_attach(biped, weapon, mods);
            t_biped = before;
        }

        void* __cdecl LoadAndAttach(void* item, void* model, int slot, TESObjectREFR* wearer, void* node)
        {
            void* made = g_load(item, model, slot, wearer, node);
            const int ms = g_slow;
            if (ms && t_biped && wearer && wearer != Player() && GetCurrentThreadId() != g_mainThread)
            {
                ++g_slowed;
                Sleep(ms);
                if (!*reinterpret_cast<void**>(t_biped + kWeaponSlotItem))
                {
                    ++g_emptied;
                    LOG_ERROR("Models: the weapon of %08X was taken away while the game was putting it on", RefId(wearer));
                }
            }
            return made;
        }
    }

    void LabGearWait(bool on) { g_off = !on; }

    void LabWeaponSlow(int ms)
    {
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        if (!g_attach && HookStart(kAttachWeapon, kStart, sizeof(kStart), reinterpret_cast<const void*>(&AttachWeapon), g_attach))
            for (uintptr_t at = kAttachWeapon + sizeof(kStart); at < kAttachWeapon + 0x180; ++at)
                if (*reinterpret_cast<const uint8_t*>(at) == 0xE8 &&
                    at + 5 + *reinterpret_cast<const int32_t*>(at + 1) == kLoadAndAttach)
                    HookCall(at, reinterpret_cast<const void*>(&LoadAndAttach), g_load);
        g_slow = ms;
    }

    std::string LabGear()
    {
        return "gearwait=" + std::to_string(g_off ? 0 : 1) + " hooked=" + std::to_string(g_load != nullptr) + " slow=" +
            std::to_string(g_slow.load()) + " slowed=" + std::to_string(g_slowed.load()) + " emptied=" +
            std::to_string(g_emptied.load()) + " waits=" + std::to_string(g_waits.load());
    }
#endif
}
