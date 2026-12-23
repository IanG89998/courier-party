// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/engine_guards.h"

#include "coop/clock.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>

#include <atomic>
#include <cstring>

// From Sufficingpit29's fork (https://github.com/Sufficingpit29/NewVegasCoop, bef2f0b), put together in one file:
// 1. MobileObject::InitHavok asks for each animation slot's clip as a cell loads and uses it with no null check.
// 2. An actor that goes away is taken out of the others' lists of actors to walk around, but only once per list,
//    and DetailedActorPathHandler's avoidance adds one again without looking while it is already avoiding: what is
//    left points at a deleted actor. Co-op deletes actors often (stand-ins, copies of the host's NPCs).
// 3. MiddleHighProcess::Update asks the current package for its radius when there may be none.
namespace game
{
    namespace
    {
        std::atomic<uint32_t> g_noPackage{0}, g_leftInLists{0};
        volatile LONG g_noClip = 0;

        // mov ecx, [ebp-50h] (the clip); call the clip's model
        constexpr uint8_t kClipBytes[] = {0x8B, 0x4D, 0xB0, 0xE8};
        uintptr_t g_clipModel = 0, g_clipBack = addr::kInitHavokClipUse + 8, g_clipNext = addr::kInitHavokNextSlot;

        __declspec(naked) void ClipUse()
        {
            __asm {
                mov ecx, dword ptr [ebp - 0x50]
                test ecx, ecx
                je none
                call dword ptr [g_clipModel]
                jmp dword ptr [g_clipBack]
            none:
                lock inc dword ptr [g_noClip]
                jmp dword ptr [g_clipNext]
            }
        }

        bool GuardClip()
        {
            auto* site = reinterpret_cast<uint8_t*>(addr::kInitHavokClipUse);
            if (std::memcmp(site, kClipBytes, sizeof(kClipBytes)) != 0)
                return false;
            int32_t rel;
            std::memcpy(&rel, site + 4, 4);
            g_clipModel = addr::kInitHavokClipUse + 8 + rel;
            DWORD old;
            if (g_clipModel != addr::kClipModel || !VirtualProtect(site, 8, PAGE_EXECUTE_READWRITE, &old))
                return false;
            site[0] = 0xE9;
            rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ClipUse) - (addr::kInitHavokClipUse + 5));
            std::memcpy(site + 1, &rel, 4);
            site[5] = site[6] = site[7] = 0x90;
            VirtualProtect(site, 8, old, &old);
            FlushInstructionCache(GetCurrentProcess(), site, 8);
            return true;
        }

        struct Node { void* data; Node* next; };
        using ForgetRefFn = void(__thiscall*)(void* handler, TESObjectREFR* ref);
        ForgetRefFn g_forgetRef = nullptr;

        void __fastcall ForgetRef(uint8_t* handler, void*, TESObjectREFR* ref)
        {
            g_forgetRef(handler, ref);
            if (!handler || !ref || !IsActor(ref))
                return;
            auto* list = reinterpret_cast<Node*>(handler + addr::kPathAvoidList);
            uint32_t left = 0;
            for (Node* n = list; n && left < 1024; n = n->next)
                left += n->data == ref;
            if (!left)
                return;
            void* item = ref;
            for (uint32_t i = 0; i < left; ++i)
                reinterpret_cast<void(__thiscall*)(void*, void* const*)>(addr::kListRemove)(list, &item);
            if (!list->data && !list->next)
                reinterpret_cast<void(__thiscall*)(void*)>(addr::kPathHandlerReset)(handler);   // as the game does
            if ((g_leftInLists += left) <= 20)
                LOG_INFO("AI: %08X was in another actor's list of actors to walk around %u more times; removed",
                    RefId(ref), left);
        }

        bool GuardAvoidList()
        {
            auto* slot = reinterpret_cast<uintptr_t*>(addr::kPathForgetRefSlot);
            DWORD old;
            if (*slot != addr::kPathForgetRef || !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
                return false;
            g_forgetRef = reinterpret_cast<ForgetRefFn>(*slot);
            *slot = reinterpret_cast<uintptr_t>(&ForgetRef);
            VirtualProtect(slot, sizeof(*slot), old, &old);
            return true;
        }

        uint32_t __fastcall PackageRadius(void* package, void*, void* actor)
        {
            if (package)
                return reinterpret_cast<uint32_t(__thiscall*)(void*, void*)>(addr::kPackageRadius)(package, actor);
            ++g_noPackage;
            return 0;
        }

        bool GuardPackage()
        {
            uintptr_t was = HookCall(addr::kPackageRadiusCall, reinterpret_cast<const void*>(&PackageRadius));
            if (was && was != addr::kPackageRadius)
                HookCall(addr::kPackageRadiusCall, reinterpret_cast<const void*>(was));   // another mod's
            return was == addr::kPackageRadius;
        }
    }

    void InstallEngineGuards()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        bool clip = GuardClip(), list = GuardAvoidList(), package = GuardPackage();
        LOG_INFO("Guards: missing animation clip %s, deleted actor in a walk-around list %s, NPC without a package %s",
            clip ? "on" : "OFF (not the game's own code)", list ? "on" : "OFF (not the game's own code)",
            package ? "on" : "OFF (not the game's own code)");
    }

    void LogEngineGuards(uint32_t now)
    {
        static uint32_t s_told = 0, s_next = 0;
        if (!coop::IsDue(now, s_next))
            return;
        s_next = now + 60000;
        uint32_t clip = static_cast<uint32_t>(g_noClip), list = g_leftInLists, package = g_noPackage;
        if (clip + list + package == s_told)
            return;
        s_told = clip + list + package;
        LOG_INFO("Guards: so far %u missing animation clips, %u deleted actors left in walk-around lists, %u NPCs "
            "without a package (each could have crashed the game)", clip, list, package);
    }
}
