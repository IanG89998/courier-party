// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/game.h"
#include "game/addresses.h"
#include "game/internal.h"
#include "coop/group_fights.h"
#include "coop/host_npcs.h"
#include "log.h"
#include "nvse/PluginAPI.h"
#include "nvse/GameExtraData.h"
#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

// A friend's game: NPCs the host runs are hurt and killed by the host's game only (coop/host_npcs.h).
namespace game
{
    namespace
    {
        constexpr uint32_t kEventOnDeath = 0x10, kEventOnMurder = 0x20, kEventOnStartCombat = 0x8000;
        constexpr uint32_t kHeldAtLeastMs = 1000;

        struct HeldDeath
        {
            uint32_t killer = 0;
            uint32_t events = 0;
            uint32_t since = 0;
        };

        std::atomic<bool> g_friendGame{false};
        std::mutex g_hostNpcsLock;   // the game also hurts actors on its AI threads
        std::unordered_map<uint32_t, bool> g_hostNpcs;   // our refs of the NPCs the host runs; true: dead there
        std::map<uint32_t, HeldDeath> g_heldDeaths;
        std::map<uint32_t, uint32_t> g_saidHurt;
        std::atomic<uint32_t> g_hurtsRefused{0}, g_killsRefused{0};
        thread_local int g_modsOwn = 0;

        uintptr_t g_killFn = 0, g_damageFn = 0, g_markEventFn = 0;

        coop::HostNpcFacts FactsOf(TESObjectREFR* actor, const TESForm* by)
        {
            coop::HostNpcFacts f;
            f.friendGame = g_friendGame.load(std::memory_order_relaxed);
            if (!f.friendGame || !actor || actor == Player() || !IsActor(actor))
            {
                f.friendGame = false;
                return f;
            }
            f.modsOwn = g_modsOwn > 0;
            f.byOurPlayer = by && by == Player();
            {
                std::lock_guard<std::mutex> lock(g_hostNpcsLock);
                auto it = g_hostNpcs.find(actor->refID);
                f.hostRuns = it != g_hostNpcs.end();
                f.deadOnHost = f.hostRuns && it->second;
            }
            using Teammate = bool(__thiscall*)(TESObjectREFR*);
            bool standIn = actor->baseForm && std::find(g_standInBases.begin(), g_standInBases.end(),
                actor->baseForm->refID) != g_standInBases.end();
            f.companion = !standIn && reinterpret_cast<Teammate>(addr::kActorIsTeammate)(actor);
            return f;
        }

        void SayRefused(const char* what, TESObjectREFR* actor, const TESForm* by, float amount)
        {
            uint32_t now = GetTickCount(), more = 0;
            {
                std::lock_guard<std::mutex> lock(g_hostNpcsLock);
                uint32_t& said = g_saidHurt[actor->refID];
                if (said && now - said < 5000)
                    return;
                said = now ? now : 1;
                more = g_hurtsRefused.exchange(0);
            }
            LOG_INFO("NPCs: %s (%08X) not %s here by %08X (%.1f; %u hurts refused so far since the last line): the "
                "host's game decides that", Name(actor), actor->refID, what, by ? by->refID : 0, amount, more);
        }

        void __fastcall KillHook(TESObjectREFR* actor, void*, TESObjectREFR* killer, float damage)
        {
            if (!coop::HurtHere(FactsOf(actor, killer)))
            {
                ++g_killsRefused;
                SayRefused("killed", actor, killer, damage);
                return;
            }
            reinterpret_cast<void(__thiscall*)(TESObjectREFR*, TESObjectREFR*, float)>(g_killFn)(actor, killer, damage);
        }

        // health, fatigue and the limbs' conditions
        bool IsBodyValue(int value) { return value == 16 || value == 22 || (value >= 25 && value <= 31); }

        void __fastcall DamageHook(TESObjectREFR* actor, void*, int value, float change, TESObjectREFR* by)
        {
            if (change < 0 && IsBodyValue(value) && !coop::HurtHere(FactsOf(actor, by)))
            {
                ++g_hurtsRefused;
                SayRefused("hurt", actor, by, change);
                return;
            }
            reinterpret_cast<void(__thiscall*)(TESObjectREFR*, int, float, TESObjectREFR*)>(g_damageFn)(actor, value,
                change, by);
        }

        using MarkEventFn = bool(__cdecl*)(TESForm*, ExtraDataList*, uint32_t);

        const Script* GroupTurnsScript(ExtraDataList* extra)
        {
            const auto* script = static_cast<const ExtraScript*>(extra->GetByType(kExtraData_Script));
            return script && script->script && coop::GroupTurns(script->script->refID) ? script->script : nullptr;
        }

        // Those whose fight with a friend has had its event, or since when it is awaited
        struct Turned { bool done = false; uint32_t since = 0; };
        std::map<uint32_t, Turned> g_turned;
        std::mutex g_turnedLock;

        // The host's game: does a friend's character count as the player for this one's script? (coop/group_fights.h)
        bool TurnsGroup(const TESForm* by, ExtraDataList* extra)
        {
            if (!by || !extra || g_friendGame.load(std::memory_order_relaxed) ||
                !IsStandIn(static_cast<const TESObjectREFR*>(by)))
                return false;
            const Script* script = GroupTurnsScript(extra);
            if (!script)
                return false;
            const auto* actor = reinterpret_cast<const TESObjectREFR*>(reinterpret_cast<uint8_t*>(extra) -
                offsetof(TESObjectREFR, extraDataList));
            LOG_INFO("NPCs: %08X starts to fight a friend: their group turns on all players (script %08X)", actor->refID,
                script->refID);
            std::lock_guard<std::mutex> lock(g_turnedLock);
            g_turned[actor->refID].done = true;
            return true;
        }

        bool __cdecl MarkEventHook(TESForm* by, ExtraDataList* extra, uint32_t event)
        {
            if (event == kEventOnStartCombat && TurnsGroup(by, extra))
                by = Player();
            if ((event == kEventOnDeath || event == kEventOnMurder) && extra &&
                g_friendGame.load(std::memory_order_relaxed))
            {
                // both events are only ever marked on the actor that died
                auto* actor = reinterpret_cast<TESObjectREFR*>(reinterpret_cast<uint8_t*>(extra) -
                    offsetof(TESObjectREFR, extraDataList));
                if (!coop::DeathEventNow(FactsOf(actor, by)))
                {
                    std::lock_guard<std::mutex> lock(g_hostNpcsLock);
                    HeldDeath& held = g_heldDeaths[actor->refID];
                    held.killer = by ? by->refID : 0;
                    held.events |= event;
                    held.since = GetTickCount();
                    return false;
                }
            }
            return reinterpret_cast<MarkEventFn>(g_markEventFn)(by, extra, event);
        }

        std::string BytesAt(uintptr_t at)
        {
            std::string out;
            char hex[4];
            for (int i = 0; i < 16; ++i)
            {
                snprintf(hex, sizeof(hex), "%02X ", reinterpret_cast<const uint8_t*>(at)[i]);
                out += hex;
            }
            return out;
        }

        // Whole when the function starts as the game's does; when another plugin put a jump there, ours goes before it
        bool HookOver(uintptr_t function, const uint8_t* expect, size_t length, const void* to, const char* what,
            uintptr_t& original)
        {
            if (HookStart(function, expect, length, to, original))
                return true;
            auto* at = reinterpret_cast<uint8_t*>(function);
            if (at[0] == 0xE9)
            {
                int32_t rel;
                std::memcpy(&rel, at + 1, 4);
                uintptr_t was = function + 5 + rel;
                DWORD old;
                if (VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
                {
                    original = was;   // before the jump is ours: another thread may take it at once
                    rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (function + 5));
                    std::memcpy(at + 1, &rel, 4);
                    VirtualProtect(at, 5, old, &old);
                    FlushInstructionCache(GetCurrentProcess(), at, 5);
                    LOG_DEBUG("NPCs: another plugin hooks %s (%08X); ours passes on to it", what,
                        static_cast<unsigned>(was));
                    return true;
                }
            }
            LOG_WARN("NPCs: %s doesn't start as expected: %s", what, BytesAt(function).c_str());
            return false;
        }
    }

    ModsOwnHurt::ModsOwnHurt() { ++g_modsOwn; }
    ModsOwnHurt::~ModsOwnHurt() { --g_modsOwn; }

    bool InstallHostNpcGuards()
    {
        static const uint8_t kKill[] = {0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08};
        static const uint8_t kDamage[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C};
        static const uint8_t kMark[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};
        if (!g_killFn)
            HookOver(addr::kActorKill, kKill, sizeof(kKill), reinterpret_cast<const void*>(&KillHook), "Kill", g_killFn);
        if (!g_damageFn)
            HookOver(addr::kActorDamageValue, kDamage, sizeof(kDamage),
                reinterpret_cast<const void*>(&DamageHook), "DamageActorValue", g_damageFn);
        if (!g_markEventFn)
            HookOver(addr::kMarkScriptEvent, kMark, sizeof(kMark),
                reinterpret_cast<const void*>(&MarkEventHook), "MarkEvent", g_markEventFn);
        return g_killFn && g_damageFn && g_markEventFn;
    }

    void KeepHostNpcGuards()
    {
        const auto* at = reinterpret_cast<const uint8_t*>(addr::kMarkScriptEvent);
        int32_t rel;
        std::memcpy(&rel, at + 1, 4);
        if (!g_markEventFn || at[0] != 0xE9 ||
            addr::kMarkScriptEvent + 5 + rel == reinterpret_cast<uintptr_t>(&MarkEventHook))
            return;
        static const uint8_t kNone[6] = {};   // it starts with a jump: only that can be taken over
        HookOver(addr::kMarkScriptEvent, kNone, sizeof(kNone), reinterpret_cast<const void*>(&MarkEventHook), "MarkEvent",
            g_markEventFn);
    }

    // The game marks the event as someone picks a target their group has noticed, or as a group that is searching notices
    // one. Who is noticed in between gets none.
    void TurnGroupOn(TESObjectREFR* actor, TESObjectREFR* standIn, uint32_t now)
    {
        constexpr uint32_t kGameHasMs = 1000;
        if (!g_markEventFn || !GroupTurnsScript(&actor->extraDataList))
            return;
        auto* fight = reinterpret_cast<uint8_t*(__thiscall*)(TESObjectREFR*)>(
            (*reinterpret_cast<void***>(actor))[process::kVtblCombatController / 4])(actor);
        void* group = fight ? *reinterpret_cast<void**>(fight + process::kCombatGroup) : nullptr;
        if (!group || reinterpret_cast<int(__thiscall*)(void*, TESObjectREFR*)>(addr::kCombatGroupKnows)(group, standIn) <= 0)
            return;
        {
            std::lock_guard<std::mutex> lock(g_turnedLock);
            Turned& turned = g_turned[actor->refID];
            if (!turned.done && !turned.since)
                turned.since = now ? now : 1;
            if (turned.done || now - turned.since < kGameHasMs)
                return;
            turned.done = true;
        }
        LOG_INFO("NPCs: %08X fights a friend and the game didn't say so: their group turns on all players", actor->refID);
        reinterpret_cast<MarkEventFn>(addr::kMarkScriptEvent)(Player(), &actor->extraDataList, kEventOnStartCombat);
    }

    void ForgetTurnedGroups()
    {
        std::lock_guard<std::mutex> lock(g_turnedLock);
        g_turned.clear();
    }

    bool HostRunsActor(TESObjectREFR* actor)
    {
        coop::HostNpcFacts f = FactsOf(actor, nullptr);
        return f.friendGame && (f.hostRuns || f.companion);
    }

    bool IsSharedCopy(TESObjectREFR* actor)
    {
        if (!g_friendGame.load(std::memory_order_relaxed) || !actor || (actor->refID >> 24) != 0xFF)
            return false;
        std::lock_guard<std::mutex> lock(g_hostNpcsLock);
        return g_hostNpcs.count(actor->refID) != 0;
    }

    void SetHostNpcs(bool friendGame, const std::vector<std::pair<uint32_t, bool>>& npcs)
    {
        std::map<uint32_t, HeldDeath> held;
        {
            std::lock_guard<std::mutex> lock(g_hostNpcsLock);
            g_hostNpcs.clear();
            for (const auto& [ref, dead] : npcs)
                g_hostNpcs[ref] = dead;
            if (!friendGame)
            {
                g_heldDeaths.clear();
                g_saidHurt.clear();
            }
            held = g_heldDeaths;
        }
        g_friendGame = friendGame;
        for (const auto& [ref, death] : held)
        {
            TESObjectREFR* actor = LookupRef(ref);
            bool deadThere = false;
            {
                std::lock_guard<std::mutex> lock(g_hostNpcsLock);
                auto it = g_hostNpcs.find(ref);
                deadThere = it != g_hostNpcs.end() && it->second;
            }
            bool drop = !actor || (!deadThere && !IsDead(actor) && GetTickCount() - death.since > kHeldAtLeastMs);
            if (!deadThere && !drop)
                continue;
            {
                std::lock_guard<std::mutex> lock(g_hostNpcsLock);
                g_heldDeaths.erase(ref);
            }
            if (drop)
            {
                LOG_INFO("NPCs: %08X is alive again; its death here never reached its scripts", ref);
                continue;
            }
            LOG_DEBUG("NPCs: %s (%08X) is dead on the host too: its scripts hear of it now", Name(actor), ref);
            TESForm* killer = death.killer ? LookupForm(death.killer) : nullptr;
            for (uint32_t event : {kEventOnMurder, kEventOnDeath})
                if (death.events & event)
                    reinterpret_cast<MarkEventFn>(g_markEventFn)(killer, &actor->extraDataList, event);
        }
    }
}
