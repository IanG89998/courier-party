// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/pickpocket.h"

#include "coop/call_scan.h"
#include "game/addresses.h"
#include "game/internal.h"
#include "game/npcs.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"
#include "nvse/GameProcess.h"

namespace game
{
    namespace
    {
        coop::Coop* g_coop = nullptr;
        Npcs* g_npcs = nullptr;
        Script* g_knocked = nullptr;
        Script* g_warn = nullptr;
        bool g_caught = false;

        // our player is a friend and this is the copy of an NPC the host runs
        bool HostsVictim(TESObjectREFR* victim)
        {
            return g_coop && g_npcs && victim && g_coop->InGame() && g_coop->GetRole() == coop::Role::Friend &&
                g_npcs->CopiedFromHost(RefId(victim));
        }

        // BaseProcess::SetHasCaughtPlayerPickpocketting: they can't be picked again
        void SetCaughtUs(TESObjectREFR* victim)
        {
            BaseProcess* process = IsActor(victim) ? static_cast<Actor*>(victim)->baseProcess : nullptr;
            if (!process)
                return;
            constexpr size_t kSetCaughtSlot = 0x45;
            using SetFn = void(__thiscall*)(BaseProcess*, bool);
            reinterpret_cast<SetFn>((*reinterpret_cast<void***>(process))[kSetCaughtSlot])(process, true);
        }

        void __fastcall AlarmHook(TESObjectREFR* thief, void*, TESObjectREFR* victim, int item, int count)
        {
            if (!HostsVictim(victim))
            {
                reinterpret_cast<void(__thiscall*)(TESObjectREFR*, TESObjectREFR*, int, int)>(addr::kPickpocketAlarm)(
                    thief, victim, item, count);
                return;
            }
            g_caught = true;
            SetCaughtUs(victim);
        }

        // ContainerMenu::PickpocketCheck: the roll; false when caught
        bool __fastcall CheckHook(void* menu, void*, TESObjectREFR* victim, int value)
        {
            bool tell = value > 0 && HostsVictim(victim) && !KnockedOut(victim);
            g_caught = false;
            bool ok = reinterpret_cast<bool(__thiscall*)(void*, TESObjectREFR*, int)>(addr::kPickpocketCheck)(menu,
                victim, value);
            if (tell)
            {
                g_coop->SendPickpocket({0, g_npcs->HostRefOf(RefId(victim)), g_caught});
                LOG_INFO("Pickpocket: %s %s (%08X); told the host, whose people react", g_caught ? "caught by" :
                    "unnoticed by", Name(victim), RefId(victim));
            }
            return ok;
        }

        // a friend's own game would hurt nobody with it: the people there are copies
        void __cdecl PlantHook(BGSProjectile* projectile, TESObjectREFR* by, TESObjectREFR* victim, TESForm* weapon)
        {
            if (!HostsVictim(victim) || !weapon)
            {
                reinterpret_cast<void(__cdecl*)(BGSProjectile*, TESObjectREFR*, TESObjectREFR*, TESForm*)>(
                    addr::kPlantExplosive)(projectile, by, victim, weapon);
                return;
            }
            g_coop->SendPickpocket({0, g_npcs->HostRefOf(RefId(victim)), false, weapon->refID});
            LOG_INFO("Pickpocket: %08X planted live on %s (%08X); the host's game does it", weapon->refID, Name(victim),
                RefId(victim));
        }

        bool HasPlantedExplosive(TESObjectREFR* victim)
        {
            BaseProcess* process = static_cast<Actor*>(victim)->baseProcess;
            constexpr size_t kPlantedSlot = 0x388 / 4;
            using GetFn = bool(__thiscall*)(const BaseProcess*);
            return process && reinterpret_cast<GetFn>((*reinterpret_cast<void***>(process))[kPlantedSlot])(process);
        }
    }

    bool PlantExplosive(TESObjectREFR* by, TESObjectREFR* victim, uint32_t weapon)
    {
        TESForm* form = LookupForm(weapon);
        if (!by || !victim || !IsActor(victim) || IsEssential(victim) || HasPlantedExplosive(victim) || !form ||
            form->typeID != kFormType_TESObjectWEAP)
            return false;
        BGSProjectile* projectile = static_cast<TESObjectWEAP*>(form)->projectile;
        return projectile && reinterpret_cast<void*(__cdecl*)(BGSProjectile*, TESObjectREFR*, TESObjectREFR*, TESForm*)>(
            addr::kPlantExplosive)(projectile, by, victim, form);
    }

    bool InstallPickpockets(coop::Coop& coop, Npcs& npcs)
    {
        g_coop = &coop;
        g_npcs = &npcs;
        auto find = [](uintptr_t in, size_t size, uintptr_t target)
        {
            return coop::FindOnlyCall(reinterpret_cast<const uint8_t*>(in), size, in, target);
        };
        long alarm = find(addr::kPickpocketCheck, addr::kPickpocketCheckSize, addr::kPickpocketAlarm);
        long one = find(addr::kContainerItemSelected, addr::kPickpocketCheck - addr::kContainerItemSelected,
            addr::kPickpocketCheck);
        long all = find(addr::kContainerTakeAll, addr::kContainerItemSelected - addr::kContainerTakeAll,
            addr::kPickpocketCheck);
        long plant = find(addr::kContainerSwitch, addr::kContainerTakeAll - addr::kContainerSwitch,
            addr::kPlantExplosive);
        if (alarm < 0 || one < 0 || all < 0 || plant < 0)
            return false;
        HookCall(addr::kPickpocketCheck + alarm, reinterpret_cast<const void*>(&AlarmHook));
        HookCall(addr::kContainerSwitch + plant, reinterpret_cast<const void*>(&PlantHook));
        HookCall(addr::kContainerItemSelected + one, reinterpret_cast<const void*>(&CheckHook));
        HookCall(addr::kContainerTakeAll + all, reinterpret_cast<const void*>(&CheckHook));
        return true;
    }

    bool KnockedOut(TESObjectREFR* npc)
    {
        if (!g_knocked)
            g_knocked = Compile("knocked out",
                "Begin Function {}\n"
                "  SetFunctionValue GetKnockedState\n"
                "End\n");
        NVSEArrayVarInterface::Element result;
        return g_knocked && npc && g_scripts->CallFunction(g_knocked, npc, nullptr, &result, 0) &&
            result.GetNumber() != 0;
    }

    void WarnThief(TESObjectREFR* victim, TESObjectREFR* thief)
    {
        if (!g_warn)
            g_warn = Compile("warn a thief",
                "ref rThief\n"
                "ref rTopic\n"
                "Begin Function {rThief, rTopic}\n"
                "  if IsInCombat == 0\n"
                "    SayTo rThief rTopic 1\n"
                "  endif\n"
                "End\n");
        TESForm* topic = LookupForm(ids::kPickpocketTopic);
        if (g_warn && topic && victim && thief)
            g_scripts->CallFunctionAlt(g_warn, victim, 2, thief, topic);
    }

    void AttackThief(TESObjectREFR* victim, TESObjectREFR* thief)
    {
        if (!IsActor(victim) || !IsActor(thief) || !static_cast<Actor*>(victim)->baseProcess)
            return;
        constexpr size_t kFightSlot = 0x424 / 4;   // (target, group, force, aggressor, flee, stop after, cast spells, package)
        using FightFn = void(__thiscall*)(TESObjectREFR*, TESObjectREFR*, void*, int, int, int, int, int, void*);
        reinterpret_cast<FightFn>((*reinterpret_cast<void***>(victim))[kFightSlot])(victim, thief, nullptr, 1, 0, 0, 0, 1,
            nullptr);
    }

#ifdef NVCOOP_LAB
    std::string LabScreenMove(uint32_t item, int count)
    {
        struct Row { void* tile; ExtraContainerChanges::EntryData* entry; };
        struct Node { Row* row; Node* next; };
        auto* menu = *reinterpret_cast<uint8_t**>(addr::kContainerMenu);
        if (!menu || !count)
            return "no item screen is open";
        uint8_t* list = menu + (count > 0 ? layout::kContainerMenuOurs : layout::kContainerMenuTheirs);
        for (Node* n = reinterpret_cast<Node*>(list + 4); n && n->row; n = n->next)
        {
            if (!n->row->entry || !n->row->entry->type || n->row->entry->type->refID != item)
                continue;
            *reinterpret_cast<uint8_t**>(menu + layout::kContainerMenuCurrent) = list;
            *reinterpret_cast<void**>(addr::kContainerSelected) = n->row->entry;
            reinterpret_cast<void(__cdecl*)(int)>(addr::kContainerItemSelected)(count > 0 ? count : -count);
            return "clicked";
        }
        return "not on that side of the screen";
    }
#endif
}
