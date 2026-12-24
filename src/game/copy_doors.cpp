// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/copy_doors.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>

#include <atomic>

// A copy of the host's NPC still has an AI of its own. Next to a door its way leads through, that AI used the door: the
// game put the copy on the other side, where nothing is loaded for us, and unloaded it. The host's still stood there, so
// we made another, and it left the same way (session of 2026-12-23: ten copies of one scribe in two seconds, all on the
// arrival spot of the bunker's second level). Where a copy goes is the host's game's to say: it goes when the host's does.
namespace game
{
    namespace
    {
        using ActivateFn = bool(__thiscall*)(void* base, TESObjectREFR* door, TESObjectREFR* who, int arg3, int arg4, int count);
        ActivateFn g_next = nullptr;
        std::atomic<uint32_t> g_stopped{0}, g_lastWho{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_leave{false};
#endif

        bool __fastcall DoorActivate(void* base, void*, TESObjectREFR* door, TESObjectREFR* who, int arg3, int arg4, int count)
        {
            bool stop = door && who && IsSharedCopy(who) && ExtraOf(door, layout::kExtraTeleport);
#ifdef NVCOOP_LAB
            stop = stop && !g_leave;
#endif
            if (!stop)
                return g_next(base, door, who, arg3, arg4, count);
            ++g_stopped;
            if (g_lastWho.exchange(who->refID) != who->refID)
                LOG_INFO("NPCs: our copy %08X went to leave through the door %08X; it stays while the host's is here",
                    who->refID, door->refID);
            return false;
        }
    }

    bool InstallCopyDoors()
    {
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        if (!g_next && !HookStart(addr::kDoorActivate, kStart, sizeof(kStart),
                reinterpret_cast<const void*>(&DoorActivate), g_next))
            LOG_WARN("NPCs: the game's code for using a door isn't as expected; copies of the host's NPCs may leave "
                "through doors");
        return g_next != nullptr;
    }

    uint32_t CopyDoorsStopped() { return g_stopped; }

#ifdef NVCOOP_LAB
    void LabCopyDoors(bool leave) { g_leave = leave; }

    void LabUseDoor(uint32_t doorId, TESObjectREFR* who)
    {
        if (TESObjectREFR* door = LookupRef(doorId); door && door->baseForm && ExtraOf(door, layout::kExtraTeleport))
        {
            char* mind = *reinterpret_cast<char**>(reinterpret_cast<char*>(who) + layout::kActorProcess);
            auto level = [&] { return mind ? *reinterpret_cast<const int32_t*>(mind + process::kLevel) : -1; };
            auto fade = [&] { return level() ? -1 : *reinterpret_cast<const int32_t*>(mind + process::kFadeState); };
            uint32_t cell = who->parentCell ? who->parentCell->refID : 0;
            int before = level(), faded = fade();
            bool went = reinterpret_cast<ActivateFn>(addr::kDoorActivate)(door->baseForm, door, who, 0, 0, 1);
            mind = *reinterpret_cast<char**>(reinterpret_cast<char*>(who) + layout::kActorProcess);
            LOG_INFO("Lab: %08X used the door %08X: %d, process %d > %d, fade %d > %d, cell %08X > %08X", who->refID, doorId,
                went, before, level(), faded, fade(), cell, who->parentCell ? who->parentCell->refID : 0);
        }
    }
#endif
}
