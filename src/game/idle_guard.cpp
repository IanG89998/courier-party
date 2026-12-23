// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/idle_guard.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstdint>
#include <cstdio>

// An actor has eight animation slots. A special idle whose animation is of a group the actor already has loaded shares
// that group's animation, so the same one can play in its own slot and in an ordinary one. When the next idle comes,
// the game takes the old one out of its own slot, frees the animation, and leaves the other slot pointing at it; the next
// update of that actor reads it (a crash at FalloutNV.exe+108D9D, in a thread for AI). Here every slot that still plays
// it is emptied first, with the function the game uses for the idle's own slot. The game then picks an ordinary
// animation for the empty slot, as it does after any idle.
namespace game
{
    namespace
    {
        constexpr int kSlots = 8;
        constexpr uint32_t kKeepsAnimations = 0xCD;   // set: the game frees nothing here
        constexpr uint32_t kIdleAnimation = 0x18;     // AnimIdle's
        using FreeFn = void(__thiscall*)(char* animation, char** idle);
        using ClearFn = void(__thiscall*)(char* animation, int slot, float easeOut);
        FreeFn g_free = nullptr;   // the game's own
        std::atomic<uint32_t> g_freed{0}, g_shared{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        void __fastcall Free(char* animation, void*, char** idle)
        {
            char* freed = idle && *idle ? *reinterpret_cast<char**>(*idle + kIdleAnimation) : nullptr;
            ++g_freed;
            if (freed && !animation[kKeepsAnimations])
            {
                char** playing = reinterpret_cast<char**>(animation + process::kAnimSequences);
                for (int slot = 0; slot < kSlots; ++slot)
                {
                    if (playing[slot] != freed)
                        continue;
                    ++g_shared;
                    LOG_DEBUG("Idles: an idle that is freed still plays in slot %d", slot);
#ifdef NVCOOP_LAB
                    if (g_off)
                        continue;
#endif
                    reinterpret_cast<ClearFn>(addr::kClearAnimGroup)(animation, slot, 0.0f);
                }
            }
            g_free(animation, idle);
        }
    }

    void GuardFreedIdles()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        HookStart(addr::kAnimIdleFree, kStart, sizeof(kStart), reinterpret_cast<const void*>(&Free), g_free);
        if (g_free)
            LOG_INFO("Idles: an animation that is freed isn't played on");
        else
            LOG_WARN("Idles: the game's code that frees an idle isn't as expected, so two idles in a row can still crash");
    }

#ifdef NVCOOP_LAB
    void LabIdleGuard(bool on) { g_off = !on; }

    std::string LabIdles()
    {
        return "idleguard=" + std::to_string(g_free && !g_off) + " freed=" + std::to_string(g_freed.load()) +
            " shared=" + std::to_string(g_shared.load());
    }

    std::string LabIdleSlots(TESObjectREFR* ref)
    {
        const char* animation = ref && IsActor(ref) ? reinterpret_cast<const char*>(ref->GetAnimData()) : nullptr;
        if (!animation)
            return "none";
        std::string text;
        char part[64];
        for (int slot = 0; slot < kSlots; ++slot)
            if (const void* playing = reinterpret_cast<void* const*>(animation + process::kAnimSequences)[slot])
            {
                std::snprintf(part, sizeof(part), "%d:%X@%p ", slot,
                    reinterpret_cast<const uint16_t*>(animation + process::kAnimGroupIds)[slot], playing);
                text += part;
            }
        const char* idle = *reinterpret_cast<char* const*>(animation + 0x124);
        std::snprintf(part, sizeof(part), "idle=%p", idle ? *reinterpret_cast<void* const*>(idle + kIdleAnimation) : nullptr);
        text += part;
        const char* ordinary = *reinterpret_cast<char* const*>(animation + process::kAnimSequences);
        const char* file = ordinary ? *reinterpret_cast<const char* const*>(ordinary + 8) : nullptr;   // its name
        return text + " file=" + (file ? file : "-");
    }

    bool LabShareIdle(TESObjectREFR* ref)
    {
        char* animation = ref && IsActor(ref) ? reinterpret_cast<char*>(ref->GetAnimData()) : nullptr;
        const char* idle = animation ? *reinterpret_cast<char* const*>(animation + 0x124) : nullptr;
        char* special = idle ? *reinterpret_cast<char* const*>(idle + kIdleAnimation) : nullptr;
        if (!special)
            return false;   // its file isn't loaded yet
        char** playing = reinterpret_cast<char**>(animation + process::kAnimSequences);
        if (playing[0] == special)
            return true;
        constexpr uint16_t kDynamicIdle = 1;   // the group a chair's or bed's own idle is of
        reinterpret_cast<ClearFn>(addr::kClearAnimGroup)(animation, 0, 0.0f);
        playing[0] = special;
        reinterpret_cast<uint16_t*>(animation + process::kAnimGroupIds)[0] = kDynamicIdle;
        *reinterpret_cast<int*>(animation + 0x5C) = 0;   // the slot's action: at -1 the game's update never ends
        *reinterpret_cast<int*>(animation + 0x7C) = -1;   // its loops: for ever
        return true;
    }
#endif
}
