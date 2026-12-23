// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/follower_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <windows.h>

// An NPC keeps a list of the NPCs that follow it. The game takes one that is freed out of those lists, but passes over a
// leader that is still loading or that it keeps no process for at that moment. Such a leader keeps a pointer to freed
// memory, and the game crashes the next time it reads the followers: when any NPC is switched off or freed
// (FalloutNV.exe+57009C), or as an AI thread runs the NPCs nearby (+481535, +481537). The friend met it in the lab four
// times on 2026-12-22, twice with a leader that had just come from a save, so dropping the list where the mod switches a
// leader on or off (ForgetFollowers) isn't enough. Here the lists are looked through just before the game reads them, and
// an NPC that is gone is taken out. The others stay.
namespace game
{
    namespace
    {
        using NullOutFn = void(__thiscall*)(void* lists, void* ref, bool deleted);
        using RunHighFn = void(__thiscall*)(void* lists, float time, bool ignoreTorch);
        NullOutFn g_nullOut = nullptr;   // the game's own, both
        RunHighFn g_runHigh = nullptr;
        std::atomic<uint32_t> g_out{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        // Gone: its memory doesn't name an NPC that the game knows at that very place. The memory may be gone too.
        bool IsGone(const TESObjectREFR* follower)
        {
            uint32_t id = 0;
            return !ReadProcessMemory(GetCurrentProcess(), &follower->refID, &id, sizeof(id), nullptr) || !id
                || LookupRef(id) != follower;
        }

        void Clean(TESObjectREFR* leader)
        {
            if (!IsActor(leader))
                return;
            const void* extra = ExtraOf(leader, layout::kExtraFollower);
            if (!extra)
                return;
            struct Node { TESObjectREFR* actor; const Node* next; };
            TESObjectREFR* gone[16];
            int count = 0;
            for (const Node* at = At<const Node*>(extra, 0xC); at && at->actor && count < 16; at = at->next)
                if (IsGone(at->actor))
                    gone[count++] = at->actor;
            for (int i = 0; i < count; ++i)
                reinterpret_cast<void(__thiscall*)(void*, void*)>(addr::kRemoveFollower)(&leader->extraDataList, gone[i]);
            if (!count)
                return;
            uint32_t n = g_out += count;
            if (n <= 10 || n % 1000 == 0)
                LOG_WARN("NPCs: %s (%08X) led %d that are gone; taken off its list (the game would have used freed memory; "
                    "%u so far)", Name(leader), leader->refID, count, n);
        }

        void CleanAll(bool high)
        {
#ifdef NVCOOP_LAB
            if (g_off)
                return;
#endif
            const auto* lists = reinterpret_cast<const uint8_t*>(addr::kProcessManager);
            auto* objects = At<TESObjectREFR* const*>(lists, process::kManagerObjects);
            if (!objects)
                return;
            uint32_t from = high ? At<uint32_t>(lists, process::kManagerBegin) : 0;
            uint32_t to = At<uint16_t>(lists, process::kManagerObjectCount);
            if (high && At<uint32_t>(lists, process::kManagerEnd) < to)
                to = At<uint32_t>(lists, process::kManagerEnd);
            for (uint32_t i = from; i < to; ++i)
                Clean(objects[i]);
        }

        void __fastcall NullOut(void* lists, void*, void* ref, bool deleted)
        {
            CleanAll(false);
            g_nullOut(lists, ref, deleted);
        }

        // on an AI thread, which then runs the same NPCs itself
        void __fastcall RunHigh(void* lists, void*, float time, bool ignoreTorch)
        {
            CleanAll(true);
            g_runHigh(lists, time, ignoreTorch);
        }
    }

    void GuardFollowerLists()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        constexpr uint8_t kNullOutStart[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xF8, 0, 0, 0};   // push ebp; mov ebp, esp; sub esp, F8
        constexpr uint8_t kRunStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x5E, 0x89, 0xF1, 0};   // ...; push -1; push F1895E
        HookStart(addr::kNullOutTargetRef, kNullOutStart, sizeof(kNullOutStart),
            reinterpret_cast<const void*>(&NullOut), g_nullOut);
        HookStart(addr::kRunHighProcesses, kRunStart, sizeof(kRunStart),
            reinterpret_cast<const void*>(&RunHigh), g_runHigh);
        if (g_nullOut && g_runHigh)
            LOG_INFO("NPCs: followers that are gone are taken off their leader's list before the game reads it (%08X, %08X)",
                static_cast<uint32_t>(addr::kNullOutTargetRef), static_cast<uint32_t>(addr::kRunHighProcesses));
        else
            LOG_WARN("NPCs: the game's code isn't as expected at %08X or %08X (%d, %d); a leader whose followers are gone can "
                "still crash the game", static_cast<uint32_t>(addr::kNullOutTargetRef),
                static_cast<uint32_t>(addr::kRunHighProcesses), g_nullOut != nullptr, g_runHigh != nullptr);
    }

#ifdef NVCOOP_LAB
    void LabFollowerLists(bool on) { g_off = !on; }

    std::string LabFollowers()
    {
        return "followerguard=" + std::to_string(g_nullOut && g_runHigh && !g_off) + " out=" + std::to_string(g_out.load());
    }
#endif
}
