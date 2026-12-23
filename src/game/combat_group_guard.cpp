// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/combat_group_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstring>

// An NPC's combat (CombatController) points at the group it fights in, and the group lists its members. The two can come
// apart: when an NPC's old combat ends, the game takes the NPC out of its group by name, also if a new combat of the same
// NPC is in that group by then. Once a frame the game deletes every group without members. The NPC's combat then points
// at freed memory, and the game's AI thread crashed as it copied the group's targets (FalloutNV.exe+7A126, 2026-12-22).
// Now a group without members stays for as long as an NPC's combat, or the player, still points at it. The game skips
// such a group in its own updates, and the NPC's combat takes itself out of it when it ends.
// An NPC that is just being loaded with its combat isn't found that way: the game keeps no process for it yet. Its combat
// looks the group up as its loading begins, and uses it later without another look (CombatController::InitLoadGame). The
// host crashed there, on a raven whose group was gone by then (FalloutNV.exe+568646, 2026-12-22). There a group the game
// no longer has is dropped first, and the game makes the NPC a new one, as it does for a combat without a group.
// Two more places use the group of an NPC that wasn't among those the game keeps processes for as its group emptied, both
// while creatures are unloaded (2026-12-22): the end of the NPC's own combat (+5869E4), where such a group is dropped, and
// another NPC's deletion, which is taken off the targets of every group (+586540). There the NPC goes on fighting, and the
// game expects a group later, so it gets a new one at once, made as InitLoadGame makes it.
namespace game
{
    namespace
    {
        using EmptyFn = bool(__thiscall*)(void* group);
        EmptyFn g_isEmpty = nullptr;   // the game's own
        std::atomic<uint32_t> g_kept{0};
        void* g_lastKept = nullptr;
        using InitLoadFn = void(__thiscall*)(void* combat, void* buffer);
        InitLoadFn g_initLoad = nullptr;   // the game's own
        std::atomic<uint32_t> g_gone{0};
        using EndFn = void(__thiscall*)(void* combat);
        EndFn g_end = nullptr;   // the game's own
        using RemoveTargetFn = void(__thiscall*)(void* combat, TESObjectREFR* target);
        RemoveTargetFn g_removeTarget = nullptr;   // the game's own
        std::atomic<uint32_t> g_ended{0}, g_renewed{0};

        void*& GroupIn(void* combat)
        {
            return *reinterpret_cast<void**>(static_cast<uint8_t*>(combat) + process::kCombatGroup);
        }

#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_goneNext{false}, g_endNext{false};
        std::atomic<uint32_t> g_loaded{0};
        // the start of the raven's group in the crash dump: freed, and part of something else by then
        uint32_t g_freed[0x80] = {0x010A3BF4, 0x125D, 0x4102, 1, 0x100};
        // the same for a combat that ends: its list of members is what the game reads
        uint32_t g_freedMembers[0x80] = {0x01097314, 0, 0, 0, 0, 0, 0xFF7FFFFF, 0xFF7FFFFF, 0xFF7FFFFF};

        // The combat's group is gone, as the game's own mistakes leave it: the NPC is no member of the real one either.
        void LoseGroup(void* combat, void* freed)
        {
            void*& group = GroupIn(combat);
            reinterpret_cast<void(__thiscall*)(void*, void*)>(addr::kCombatGroupRemoveMember)(group,
                At<void*>(combat, process::kCombatActor));
            group = freed;
        }
#endif

        void* GroupOf(TESObjectREFR* actor)
        {
            if (actor == Player())
                return At<void*>(actor, layout::kPlayerCombatGroup);
            using GetFn = uint8_t*(__thiscall*)(TESObjectREFR*);
            uint8_t* combat = reinterpret_cast<GetFn>(
                (*reinterpret_cast<void***>(actor))[process::kVtblCombatController / 4])(actor);
            return combat ? At<void*>(combat, process::kCombatGroup) : nullptr;
        }

        // the first NPC (or the player) for which f is true, of all the game keeps processes for
        template <typename F>
        TESObjectREFR* FindActor(F f)
        {
            if (TESObjectREFR* player = Player(); player && f(player))
                return player;
            auto* manager = reinterpret_cast<const uint8_t*>(addr::kProcessManager);
            auto* objects = *reinterpret_cast<TESObjectREFR* const* const*>(manager + process::kManagerObjects);
            uint32_t used = *reinterpret_cast<const uint16_t*>(manager + process::kManagerObjectCount);
            for (uint32_t i = 0; objects && i < used; ++i)
                if (objects[i] && IsActor(objects[i]) && objects[i] != Player() && f(objects[i]))
                    return objects[i];
            return nullptr;
        }

        bool IsGroup(const void* group)
        {
            struct List { void* vtable; void* const* groups; uint16_t most, used; };
            const auto* list = *reinterpret_cast<const List* const*>(addr::kCombatManager);
            for (uint32_t i = 0; list && list->groups && i < list->used; ++i)
                if (list->groups[i] == group)
                    return true;
            return false;
        }

        // an NPC's combat, loaded from a save or with its cell, takes up its place in its group
        void __fastcall InitLoad(void* combat, void*, void* buffer)
        {
            void*& group = GroupIn(combat);
#ifdef NVCOOP_LAB
            g_loaded += group != nullptr;
            if (group && g_goneNext.exchange(false))
                group = g_freed;
            if (g_off)
                return g_initLoad(combat, buffer);
#endif
            if (group && !IsGroup(group))
            {
                group = nullptr;
                uint32_t n = ++g_gone;
                if (n <= 10 || n % 1000 == 0)
                    LOG_WARN("Combat: an NPC was loaded with a fight whose group is gone; it gets a new one (the game "
                        "would have used freed memory; %u so far)", n);
            }
            g_initLoad(combat, buffer);
        }

        // an NPC's combat is deleted, and takes the NPC out of its group; the game does without a group there
        void __fastcall End(void* combat, void*)
        {
            void*& group = GroupIn(combat);
#ifdef NVCOOP_LAB
            if (group && IsGroup(group) && g_endNext.exchange(false))
                LoseGroup(combat, g_freedMembers);
            if (g_off)
                return g_end(combat);
#endif
            if (group && !IsGroup(group))
            {
                group = nullptr;
                uint32_t n = ++g_ended;
                if (n <= 10 || n % 1000 == 0)
                    LOG_WARN("Combat: an NPC's fight ended whose group was gone already; it is not looked at (the game "
                        "would have used freed memory; %u so far)", n);
            }
            g_end(combat);
        }

        // someone is deleted, and so no longer a target of this NPC's group
        void __fastcall RemoveTarget(void* combat, void*, TESObjectREFR* gone)
        {
            void*& group = GroupIn(combat);
#ifdef NVCOOP_LAB
            if (g_off)
                return g_removeTarget(combat, gone);
#endif
            auto* actor = At<TESObjectREFR*>(combat, process::kCombatActor);
            void* manager = *reinterpret_cast<void**>(addr::kCombatManager);
            if (group && manager && !IsGroup(group))
            {
                using AddFn = bool(__thiscall*)(void* group, TESObjectREFR* actor);
                void* made = reinterpret_cast<void*(__thiscall*)(void*)>(addr::kCombatCreateGroup)(manager);
                reinterpret_cast<AddFn>(addr::kCombatGroupAddMember)(made, actor);
                auto* target = At<TESObjectREFR*>(combat, process::kCombatTarget);
                if (target && target != gone)
                {
                    reinterpret_cast<AddFn>(addr::kCombatGroupAddTarget)(made, target);
                    reinterpret_cast<void(__thiscall*)(void*, TESObjectREFR*)>(addr::kCombatGroupCountAttacker)(made, target);
                }
                group = made;   // only once it is complete: the game's AI thread reads it
                uint32_t n = ++g_renewed;
                if (n <= 10 || n % 1000 == 0)
                    LOG_WARN("Combat: the group %s (%08X) fights in is gone; it gets a new one (the game would have used "
                        "freed memory; %u so far)", actor ? Name(actor) : "?", actor ? actor->refID : 0, n);
            }
            g_removeTarget(combat, gone);
        }

        // Called once a frame for each group, on the main thread; almost always the answer is "has members".
        bool __fastcall IsEmpty(void* group, void*)
        {
            if (!g_isEmpty(group))
                return false;
#ifdef NVCOOP_LAB
            if (g_off)
                return true;
#endif
            TESObjectREFR* user = FindActor([group](TESObjectREFR* actor) { return GroupOf(actor) == group; });
            if (!user)
                return true;
            if (group != g_lastKept)
            {
                g_lastKept = group;
                uint32_t n = ++g_kept;
                if (n <= 10 || n % 1000 == 0)
                    LOG_WARN("Combat: the group %s (%08X) fights in has no members left; kept until its fight ends (the "
                        "game would have used freed memory; %u so far)", Name(user), user->refID, n);
            }
            return false;
        }
    }

    void GuardCombatGroups()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18};   // push ebp; mov ebp, esp; sub esp, 18
        HookStart(addr::kCombatInitLoadGame, kStart, sizeof(kStart),
            reinterpret_cast<const void*>(&InitLoad), g_initLoad);
        if (g_initLoad)
            LOG_INFO("Combat: an NPC loaded with a fight whose group is gone gets a new group (%08X)",
                static_cast<uint32_t>(addr::kCombatInitLoadGame));
        else
            LOG_WARN("Combat: the game's code isn't as expected at %08X; left alone, so an NPC loaded with a fight whose "
                "group is gone can still crash the game", static_cast<uint32_t>(addr::kCombatInitLoadGame));
        constexpr uint8_t kEndStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x22, 0x92, 0xF1, 0x00};
        constexpr uint8_t kRemoveStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};
        HookStart(addr::kCombatDestructor, kEndStart, sizeof(kEndStart),
            reinterpret_cast<const void*>(&End), g_end);
        HookStart(addr::kCombatRemoveTarget, kRemoveStart,
            sizeof(kRemoveStart), reinterpret_cast<const void*>(&RemoveTarget), g_removeTarget);
        if (g_end && g_removeTarget)
            LOG_INFO("Combat: a fight whose group is gone can end, and can lose a target (%08X, %08X)",
                static_cast<uint32_t>(addr::kCombatDestructor), static_cast<uint32_t>(addr::kCombatRemoveTarget));
        else
            LOG_WARN("Combat: the game's code isn't as expected (%08X %s, %08X %s); a fight whose group is gone can still "
                "crash the game there", static_cast<uint32_t>(addr::kCombatDestructor), g_end ? "is" : "is not",
                static_cast<uint32_t>(addr::kCombatRemoveTarget), g_removeTarget ? "is" : "is not");
        uintptr_t site = 0;   // the one call of IsEmpty in CombatManager::UpdateMainThread
        int found = 0;
        for (uintptr_t at = addr::kCombatUpdateMainThread; at < addr::kCombatUpdateMainThread + 0xC0; ++at)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(at) + 1, 4);
            if (*reinterpret_cast<const uint8_t*>(at) == 0xE8 && at + 5 + rel == addr::kCombatGroupIsEmpty)
            {
                site = at;
                ++found;
            }
        }
        g_isEmpty = reinterpret_cast<EmptyFn>(addr::kCombatGroupIsEmpty);
        if (found == 1 && HookCall(site, reinterpret_cast<const void*>(&IsEmpty)))
            return LOG_INFO("Combat: a group is kept while an NPC's fight still points at it (%08X)",
                static_cast<uint32_t>(site));
        g_isEmpty = nullptr;
        LOG_WARN("Combat: the game's code at %08X isn't as expected (%d calls); left alone, so a fight whose group was "
            "deleted can still crash the game", static_cast<uint32_t>(addr::kCombatUpdateMainThread), found);
    }

#ifdef NVCOOP_LAB
    void LabCombatGroupGuard(bool on) { g_off = !on; }

    std::string LabEmptyCombatGroup()
    {
        TESObjectREFR* one = FindActor([](TESObjectREFR* a) { return a != Player() && GroupOf(a); });
        if (!one || !g_isEmpty)
            return "nobody fights, or not hooked";
        void* group = GroupOf(one);
        int out = 0;
        FindActor([&](TESObjectREFR* actor)
        {
            if (GroupOf(actor) == group)
            {
                reinterpret_cast<void(__thiscall*)(void*, void*)>(addr::kCombatGroupRemoveMember)(group, actor);
                ++out;
            }
            return false;
        });
        char said[96];
        snprintf(said, sizeof(said), "%08X: %d out of its group, %s", one->refID, out,
            g_isEmpty(group) ? "now empty" : "others still in it");
        return said;
    }

    std::string LabCombatGroups()
    {
        return "groupguard=" + std::to_string(g_isEmpty && !g_off) + " kept=" + std::to_string(g_kept.load())
            + " loaded=" + std::to_string(g_loaded.load()) + " gone=" + std::to_string(g_gone.load())
            + " waiting=" + std::to_string(g_goneNext.load()) + " ended=" + std::to_string(g_ended.load())
            + " renewed=" + std::to_string(g_renewed.load()) + " endwaiting=" + std::to_string(g_endNext.load());
    }

    void LabCombatGroupGone() { g_goneNext = true; }

    void LabCombatGroupGoneAtEnd() { g_endNext = true; }

    std::string LabCombatGroupGoneForTarget()
    {
        TESObjectREFR* one = FindActor([](TESObjectREFR* a) { return a != Player() && IsGroup(GroupOf(a)); });
        if (!one)
            return "nobody fights";
        using GetFn = void*(__thiscall*)(TESObjectREFR*);
        void* combat = reinterpret_cast<GetFn>(
            (*reinterpret_cast<void***>(one))[process::kVtblCombatController / 4])(one);
        LoseGroup(combat, g_freed);
        // as when an NPC is deleted that this one doesn't fight: the game asks this of every NPC in a fight
        reinterpret_cast<RemoveTargetFn>(addr::kCombatRemoveTarget)(combat, one);
        char said[96];
        snprintf(said, sizeof(said), "%08X: lost a target, group %s", one->refID, IsGroup(GroupOf(one)) ? "new" : "gone");
        return said;
    }
#endif
}
