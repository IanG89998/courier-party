// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/weapon_wish.h"
#include "game/addresses.h"
#include "game/hook_code.h"
#include "log.h"

#include <windows.h>

#include "nvse/GameObjects.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <string>

namespace game
{
    namespace
    {
        constexpr uint32_t kHoldsMs = 2000;
        constexpr uintptr_t kSetWantSlot = 0x01087864 + 0x450;   // HighProcess's SetWantWeaponDrawn
        constexpr uintptr_t kSetWant = 0x00915D20;
        constexpr uint32_t kProcess = 0x68;

        struct Wish
        {
            std::atomic<uint32_t> ref{0}, at{0};
            std::atomic<void*> process{nullptr};
            std::atomic<bool> out{false};
        };
        std::array<Wish, 256> g_wishes;   // the game's AI threads read it: no lock, and never moved
        std::atomic<bool> g_off{false};

        using WantFn = void(__thiscall*)(TESObjectREFR* actor, bool out);
        WantFn g_want = nullptr;
        using SetWantFn = void(__thiscall*)(void* process, int out);
        SetWantFn g_setWant = nullptr;

        Wish* Find(uint32_t ref)
        {
            for (Wish& w : g_wishes)
                if (w.ref.load(std::memory_order_relaxed) == ref)
                    return &w;
            return nullptr;
        }

        void __fastcall Want(TESObjectREFR* actor, void*, bool out)
        {
            if (actor && !g_off)
                if (const Wish* w = Find(actor->refID); w && w->out != out && GetTickCount() - w->at < kHoldsMs)
                    return;
            g_want(actor, out);
        }

        // The game does it twice in a row: as above, and then right in the NPC's process
        void __fastcall SetWant(void* process, void*, int out)
        {
            if (!g_off)
                for (const Wish& w : g_wishes)
                    if (w.process.load(std::memory_order_relaxed) == process && w.out != ((out & 0xFF) != 0) &&
                        GetTickCount() - w.at < kHoldsMs)
                        return;
            g_setWant(process, out);
        }

        bool HookSetWant()
        {
            auto* slot = reinterpret_cast<uintptr_t*>(kSetWantSlot);
            DWORD was;
            if (*slot != kSetWant || !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &was))
                return false;
            g_setWant = reinterpret_cast<SetWantFn>(kSetWant);
            *slot = reinterpret_cast<uintptr_t>(&SetWant);
            VirtualProtect(slot, sizeof(*slot), was, &was);
            return true;
        }
    }

    void GuardWeaponWish()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10};
        HookStart(addr::kActorSetWeaponOut, kStart, sizeof(kStart), reinterpret_cast<const void*>(&Want), g_want);
        const bool direct = HookSetWant();
        if (g_want && direct)
        {
            LOG_INFO("Weapons: the game here doesn't draw or put away a copy's weapon against its own game");
            return;
        }
        std::string is;
        char one[4];
        for (int i = 0; i < 12; ++i)
        {
            std::snprintf(one, sizeof(one), "%02X ", reinterpret_cast<const uint8_t*>(addr::kActorSetWeaponOut)[i]);
            is += one;
        }
        LOG_WARN("Weapons: the game's code at %08X isn't as expected (%s); so some copies can keep "
            "drawing their weapon", static_cast<uint32_t>(g_want ? kSetWantSlot : addr::kActorSetWeaponOut), is.c_str());
    }

    void WishWeapon(TESObjectREFR* actor, bool out, uint32_t now)
    {
        const uint32_t ref = actor->refID;
        Wish* w = Find(ref);
        if (!w)
            for (Wish& one : g_wishes)
                if (!one.ref || now - one.at > kHoldsMs)
                {
                    w = &one;
                    break;
                }
        if (!w)
            return;   // that many copies at once: this one is as before
        w->out = out;
        w->at = now;
        w->process = *reinterpret_cast<void**>(reinterpret_cast<char*>(actor) + kProcess);
        w->ref = ref;
    }

    void WishWeaponIfWished(uint32_t ref, bool out)
    {
        if (Wish* w = Find(ref))
            w->out = out;
    }

#ifdef NVCOOP_LAB
    void LabWeaponWish(bool on) { g_off = !on; }
#endif
}
