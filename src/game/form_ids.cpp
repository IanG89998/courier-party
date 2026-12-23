// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/form_ids.h"

#include "game/addresses.h"
#include "game/hook_code.h"
#include "log.h"

#include "nvse/GameForms.h"

#include <atomic>
#include <cstdint>
#include <cstdio>

// The objects of an unloaded cell wait in the game's GarbageCollector and are deleted a few at a time, over seconds. Going
// in, an object is taken off the game's list of all forms, and once more when it is deleted. Both go by the ID alone. The
// game empties the queue before it loads cells after a journey, so it never has two objects of one ID. We load a friend's
// far cells at any time: a cell thrown out of the cell buffer was loaded again 0.3 s later, and 4 s after that the deletion
// of its old objects took the new ones off the list. Nothing found those by their ID any more. When their cell was unloaded
// in turn, the game didn't find them either and deleted them on the spot, without taking them out of the world first. Their
// occlusion planes stayed listed in freed memory, and the host crashed in many places as it travelled away (+833887,
// +852A4D, +5C4AA; 2026-12-23). So what is deleted only takes off its own entry.
namespace game
{
    namespace
    {
        using FormFn = void(__thiscall*)(TESForm* form);
        using IdFn = void(__thiscall*)(void* list, uint32_t id);
        FormFn g_removeForm = nullptr;
        IdFn g_removeFromMap = nullptr, g_freeId = nullptr;   // the game's own
        std::atomic<bool> g_on{true};
        std::atomic<uint32_t> g_times{0};
        thread_local bool t_othersId = false;

        void __fastcall RemoveFormHook(TESForm* form, void*)
        {
            TESForm* listed = form && form->refID
                ? reinterpret_cast<TESForm*(__cdecl*)(uint32_t)>(layout::kGetFormByNumericId)(form->refID) : nullptr;
            const bool before = t_othersId;
            t_othersId = g_on && listed && listed != form;
            if (t_othersId)
            {
                const uint32_t times = ++g_times;
                if (times == 1 || times % 1000 == 0)
                    LOG_INFO("Forms: %08X is deleted after a newer object with its ID was loaded; the newer one stays "
                        "listed (%u times)", form->refID, times);
            }
            g_removeForm(form);
            t_othersId = before;
        }

        void __fastcall RemoveFromMapHook(void* map, void*, uint32_t id)
        {
            if (!t_othersId)
                g_removeFromMap(map, id);
        }

        // gives an ID made in play (FF...) back for the next new object
        void __fastcall FreeIdHook(void* data, void*, uint32_t id)
        {
            if (!t_othersId)
                g_freeId(data, id);
        }
    }

    bool InstallFormIdGuard()
    {
        if (g_removeForm)
            return true;
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};
        if (!HookCall(layout::kFormRemoveMapCall, reinterpret_cast<const void*>(&RemoveFromMapHook), g_removeFromMap) ||
            !HookCall(layout::kFormRemoveFreeIdCall, reinterpret_cast<const void*>(&FreeIdHook), g_freeId) ||
            !HookStart(layout::kFormRemoveFromLists, kStart, sizeof(kStart),
                reinterpret_cast<const void*>(&RemoveFormHook), g_removeForm))
        {
            LOG_WARN("Forms: the game's form list isn't as expected (another plugin?); an object deleted late can take a "
                "newer one with its ID off the list");
            return false;
        }
        return true;
    }

    void LabFormIdGuard(bool on) { g_on = on; }

    std::string FormIdGuardText()
    {
        char out[60];
        std::snprintf(out, sizeof(out), "formids kept=%u on=%d", g_times.load(), g_on.load());
        return out;
    }
}
