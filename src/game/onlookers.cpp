// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/onlookers.h"

#include "coop/bodyguards.h"
#include "coop/call_scan.h"
#include "coop/clock.h"
#include "coop/coop.h"
#include "game/addresses.h"
#include "game/companions.h"
#include "game/game.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "game/standins.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 200;

        // read while the game looks around, which it may do in another thread
        struct Attacked { std::atomic<uint32_t> who{0}, by{0}; };
        Attacked g_attacked[coop::kMaxFriends];
        std::atomic<bool> g_any{false};
        std::atomic<uint32_t> g_guards[coop::kBodyguards.size()] = {};
        std::atomic<uint32_t> g_steps{0};
        bool g_installed = false;
        uint32_t g_nextLook = 0;

        uint32_t AttackerOfStandIn(uint32_t ref)
        {
            if (g_any.load(std::memory_order_relaxed))
                for (const Attacked& a : g_attacked)
                    if (a.who.load(std::memory_order_relaxed) == ref)
                        return a.by.load(std::memory_order_relaxed);
            return 0;
        }

        template <uint32_t Slot>
        void* AskTarget(TESObjectREFR* target)
        {
            return reinterpret_cast<void*(__thiscall*)(TESObjectREFR*)>((*reinterpret_cast<void***>(target))[Slot / 4])(target);
        }

        // Inside the game's step: a friend's character never has a fight of its own, so it was no one's to look at.
        // Whom it fights is who fights it, as with the player.
        void* __fastcall FightTargetOf(TESObjectREFR* target)
        {
            if (uint32_t by = AttackerOfStandIn(target->refID))
                return LookupRef(by);
            return AskTarget<0x42C>(target);
        }

        void* __fastcall FightOf(TESObjectREFR* target)   // only asked whether there is one
        {
            if (AttackerOfStandIn(target->refID))
                return target;
            return AskTarget<0x428>(target);
        }

        uintptr_t g_was[3] = {};   // the replaced instructions, not used
        const uintptr_t g_back[3] = {addr::kOnlookerTarget[0] + 8, addr::kOnlookerFight + 8, addr::kOnlookerTarget[1] + 8};

        // in place of "mov eax, [edx + slot]; call eax", with the one asked in ecx
        __declspec(naked) void FirstTargetStub() { __asm { call FightTargetOf } __asm { jmp dword ptr [g_back] } }
        __declspec(naked) void FightStub() { __asm { call FightOf } __asm { jmp dword ptr [g_back + 4] } }
        __declspec(naked) void SecondTargetStub() { __asm { call FightTargetOf } __asm { jmp dword ptr [g_back + 8] } }

        using InTalkFn = bool(__thiscall*)(TESObjectREFR*);
        InTalkFn g_inTalk = nullptr;

        bool __fastcall InTalkFor(TESObjectREFR* actor, TESObjectREFR* target)
        {
            if (!g_inTalk(actor))
                return false;
            if (!target || !IsStandIn(target))
                return true;
            LOG_DEBUG("Fights: %08X is in a conversation and fights another player's character %08X", RefId(actor),
                RefId(target));
            return false;
        }

        // in place of the command's call: the actor is in ecx, the target in the command's first local
        __declspec(naked) void InTalkStub() { __asm { mov edx, [ebp - 4] } __asm { jmp InTalkFor } }

        // the game looks at one actor for another: (whom, who looks, ...)
        using DetectFn = void(__thiscall*)(void*, TESObjectREFR*, TESObjectREFR*, void*, void*, int, float, float);
        DetectFn g_detect = nullptr;

        void __fastcall DetectHook(void* process, void*, TESObjectREFR* whom, TESObjectREFR* looker, void* changed,
            void* params, int aggression, float confidence, float strength)
        {
            g_detect(process, whom, looker, changed, params, aggression, confidence, strength);
            if (!whom || !looker || whom == looker || !AttackerOfStandIn(whom->refID) || IsStandIn(looker) ||
                IsTeammate(looker))
                return;
            for (const std::atomic<uint32_t>& guard : g_guards)
                if (guard.load(std::memory_order_relaxed) == looker->refID)
                    return;
            ++g_steps;
            reinterpret_cast<bool(__thiscall*)(void*, TESObjectREFR*, TESObjectREFR*)>(addr::kOnlookerStep)(process,
                looker, whom);
        }

        // From the moment their group has it as an enemy, as with the player. Someone who attacks picks a target only a
        // second or two later, and those near are asked for help then: too late to become an onlooker.
        bool Fights(TESObjectREFR* actor, TESObjectREFR* standIn)
        {
            return CombatTarget(actor) == RefId(standIn) ||
                reinterpret_cast<bool(__thiscall*)(TESObjectREFR*, TESObjectREFR*)>(addr::kFightsWith)(actor, standIn);
        }

        // the nearest of those who fight it
        uint32_t WhoFights(TESObjectREFR* standIn, const std::vector<TESObjectREFR*>& actors)
        {
            coop::Pose here, at;
            if (!GetPose(standIn, here))
                return 0;
            uint32_t nearest = 0;
            float best = 0;
            for (TESObjectREFR* a : actors)
            {
                if (IsDead(a) || IsStandIn(a) || !InCombat(a) || !Fights(a, standIn) || !GetPose(a, at) ||
                    at.space != here.space)
                    continue;
                if (float d = std::hypot(at.x - here.x, at.y - here.y); !nearest || d < best)
                {
                    best = d;
                    nearest = RefId(a);
                }
            }
            return nearest;
        }
    }

    bool InstallOnlookers()
    {
        if (g_installed)
            return true;
        constexpr uint8_t kAskTarget[] = {0x8B, 0x82, 0x2C, 0x04, 0x00, 0x00, 0xFF, 0xD0};
        constexpr uint8_t kAskFight[] = {0x8B, 0x82, 0x28, 0x04, 0x00, 0x00, 0xFF, 0xD0};
        const bool inside =
            HookStart(addr::kOnlookerTarget[0], kAskTarget, 8, reinterpret_cast<const void*>(&FirstTargetStub), g_was[0]) &&
            HookStart(addr::kOnlookerFight, kAskFight, 8, reinterpret_cast<const void*>(&FightStub), g_was[1]) &&
            HookStart(addr::kOnlookerTarget[1], kAskTarget, 8, reinterpret_cast<const void*>(&SecondTargetStub), g_was[2]);
        g_installed = inside && HookCall(addr::kDetectActorCall, reinterpret_cast<const void*>(&DetectHook), g_detect);
        if (g_installed)
            LOG_INFO("Onlookers: a fight against a friend has them as one against the host");
        else
            LOG_WARN("Onlookers: the game's step isn't as expected; more people join a fight against a friend");
        return g_installed;
    }

    bool InstallFightsInTalks()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        const auto* code = reinterpret_cast<const uint8_t*>(addr::kStartCombatCommand);
        const long call = coop::FindOnlyCall(code, addr::kStartCombatCommandSize, addr::kStartCombatCommand,
            addr::kIsInDialogue);
        // after it: movzx ecx, al; test ecx, ecx; je; mov edx, [ebp - 4], the target
        constexpr uint8_t kAfter[] = {0x0F, 0xB6, 0xC8, 0x85, 0xC9, 0x74, 0x28, 0x8B, 0x55, 0xFC};
        s_done = call >= 0 && std::memcmp(code + call + 5, kAfter, sizeof(kAfter)) == 0 &&
            HookCall(addr::kStartCombatCommand + call, reinterpret_cast<const void*>(&InTalkStub), g_inTalk);
        if (s_done)
            LOG_INFO("Fights: someone in a conversation fights back against a friend too");
        else
            LOG_WARN("Fights: the game's code isn't as expected; someone in a conversation ignores a friend's hits");
        return s_done;
    }

#ifdef NVCOOP_LAB
    bool LabInTalk(TESObjectREFR* actor)
    {
        return IsActor(actor) && static_cast<Actor*>(actor)->baseProcess &&
            reinterpret_cast<InTalkFn>(addr::kIsInDialogue)(actor);
    }
#endif

    void UpdateOnlookers(coop::Coop& coop, const StandIns& standIns, uint32_t now)
    {
        if (!g_installed || !coop::IsDue(now, g_nextLook))
            return;
        g_nextLook = now + kLookMs;
        size_t n = 0;
        if (coop.GetRole() == coop::Role::Host && coop.InGame() && !coop.Remotes().empty())
        {
            std::vector<TESObjectREFR*> actors;
            NearbyActors(actors);
            for (const auto& [id, remote] : coop.Remotes())
            {
                TESObjectREFR* standIn = standIns.Character(id);
                if (standIn)
                    for (TESObjectREFR* a : actors)
                        if (!IsDead(a) && InCombat(a) && CombatTarget(a) == RefId(standIn))
                            TurnGroupOn(a, standIn, now);
                uint32_t by = standIn && n < std::size(g_attacked) ? WhoFights(standIn, actors) : 0;
                if (!by)
                    continue;
                if (g_attacked[n].who != RefId(standIn))
                    LOG_INFO("Onlookers: %s is fought by %08X", coop.NameOf(id).c_str(), by);
                g_attacked[n].by = by;
                g_attacked[n++].who = RefId(standIn);
            }
        }
        if (!n && !g_any)
            return;
        for (size_t i = n; i < std::size(g_attacked); ++i)
            g_attacked[i].who = g_attacked[i].by = 0;
        if (n)
            for (size_t i = 0; i < coop::kBodyguards.size(); ++i)
                g_guards[i] = GuardIsHired(coop::kBodyguards[i].ref) ? coop::kBodyguards[i].ref : 0;
        if (!n)
        {
            ForgetTurnedGroups();
            LOG_INFO("Onlookers: that fight is over (%u looks at it)", g_steps.exchange(0));
        }
        g_any = n > 0;
    }
}
