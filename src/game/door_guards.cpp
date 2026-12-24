// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/door_guards.h"

#include "game/hook_code.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstdint>
#include <cstring>

// When a guarded door is used, the game tells each guard of it who did, and a guard near enough for their AI to run fully
// looks at that person at once, without asking whether there is one. SetOpenState names nobody, and that is how we set a
// door as the other player's game has it. The friend's game crashed so in Gomorrah (2026-12-24). Then the guards aren't
// told. Our player isn't named instead, as they could turn on a player who did nothing; whoever really opened the door is
// named in their own game, and its guards are told there.
namespace game
{
    namespace
    {
        constexpr uintptr_t kTellGuards = 0x004213C0;       // ExtraDataList::NotifyGuardsAboutActivation
        constexpr uintptr_t kTellGuardsCall = 0x005735E5;   // in TESObjectREFR::Activate
        using TellFn = void(__thiscall*)(void* extras, TESObjectREFR* used, TESObjectREFR* user);
        TellFn g_tell = nullptr;   // the game's own
#ifdef NVCOOP_LAB
        constexpr uint8_t kExtraGuards = 0x7C;
        constexpr uintptr_t kAddGuard = 0x00421310;   // ExtraDataList::AddGuard
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_told{0}, g_nobody{0};
#endif

        void __fastcall TellGuards(void* extras, void*, TESObjectREFR* used, TESObjectREFR* user)
        {
#ifdef NVCOOP_LAB
            if (ExtraOf(used, kExtraGuards))
                ++(user ? g_told : g_nobody);
            if (g_off)
                return g_tell(extras, used, user);
#endif
            if (user)
                g_tell(extras, used, user);
        }
    }

    void GuardDoorsUsedByNobody()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        int32_t rel;
        std::memcpy(&rel, reinterpret_cast<const void*>(kTellGuardsCall + 1), sizeof(rel));
        if (kTellGuardsCall + 5 + rel == kTellGuards && HookCall(kTellGuardsCall, reinterpret_cast<const void*>(&TellGuards), g_tell))
            LOG_INFO("Doors: guards aren't told of a door that nobody used");
        else
            LOG_WARN("Doors: the game's call that tells guards of a used door isn't as expected, so setting one can crash");
    }

#ifdef NVCOOP_LAB
    void LabDoorGuards(bool on) { g_off = !on; }

    std::string LabDoorGuards()
    {
        return "doorguards=" + std::to_string(g_tell && !g_off) + " told=" + std::to_string(g_told.load()) + " nobody=" +
            std::to_string(g_nobody.load());
    }

    std::string LabGuardDoor(TESObjectREFR* door, TESObjectREFR* guard)
    {
        if (!door || !guard || IsActor(door) || !IsActor(guard))
            return "guarddoor <door> <NPC>";
        reinterpret_cast<void(__thiscall*)(void*, TESObjectREFR*)>(kAddGuard)(&door->extraDataList, guard);
        return ExtraOf(door, kExtraGuards) ? "guarded" : "not guarded";
    }
#endif
}
