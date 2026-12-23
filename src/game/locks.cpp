// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/locks.h"

#include "game/internal.h"

#include <windows.h>

#include <cmath>
#include <cstring>

namespace game
{
    namespace
    {
        Script* g_lockLevel = nullptr;
        Script* g_detects = nullptr;
        Script* g_inFaction = nullptr;
        Script* g_attack = nullptr;
        LockUse g_lockUse;
        bool g_hasLockUse = false;
#ifdef NVCOOP_LAB
        uint32_t g_labScreenUntil = 0;
#endif

        uint8_t* LockData(const TESObjectREFR* ref)
        {
            const void* lock = ExtraOf(ref, layout::kExtraLock);
            return lock ? *reinterpret_cast<uint8_t* const*>(static_cast<const char*>(lock) + layout::kLockData) :
                nullptr;
        }
    }

    bool IsTerminalRef(const TESObjectREFR* ref)
    {
        return ref && ref->baseForm && ref->baseForm->typeID == kFormType_BGSTerminal;
    }

    bool IsLockableRef(const TESObjectREFR* ref)
    {
        if (!ref || !ref->baseForm)
            return false;
        uint8_t type = ref->baseForm->typeID;
        return type == kFormType_TESObjectDOOR || type == kFormType_TESObjectCONT || type == kFormType_BGSTerminal;
    }

    int LockLevelOf(TESObjectREFR* ref)
    {
        if (!g_lockLevel)
            g_lockLevel = Compile("lock level",
                "int iLevel\n"
                "Begin Function {}\n"
                "  set iLevel to GetLockLevel\n"
                "  SetFunctionValue iLevel\n"
                "End\n");
        return g_lockLevel && ref ? static_cast<int>(Number(g_lockLevel, ref)) : -1;
    }

    int LockTier(TESObjectREFR* ref)
    {
        if (IsTerminalRef(ref))
        {
            // as the hacking screen reckons it (and pays its XP): the terminal's difficulty, or this one's own
            using HackTierFn = int(__thiscall*)(TESForm* terminal, TESObjectREFR* ref);
            int tier = reinterpret_cast<HackTierFn>(addr::kTerminalHackTier)(ref->baseForm, ref);
            return tier < 0 ? 0 : tier > 5 ? 5 : tier;
        }
        int level = LockLevelOf(ref);
        using ToTierFn = int(__cdecl*)(int level);
        int tier = reinterpret_cast<ToTierFn>(addr::kLockLevelToTier)(level < 0 ? 0 : level);
        return tier < 0 ? 0 : tier > 5 ? 5 : tier;
    }

    bool LockNamesKey(const TESObjectREFR* ref)
    {
        const uint8_t* data = LockData(ref);
        return data && At<TESForm*>(data, layout::kLockKey) != nullptr;
    }

    bool PlayerHasKeyFor(TESObjectREFR* ref)
    {
        const uint8_t* data = LockData(ref);
        TESForm* key = data ? At<TESForm*>(data, layout::kLockKey) : nullptr;
        return key && ItemCount(Player(), key) > 0;
    }

    int32_t LockXp(net::LockHow how, int tier)
    {
        if (how == net::LockHow::Key || tier < 0 || tier > 4)
            return 0;
        // the activities the game's own screens pass: 2 hacking (HackingMenu), 3 lockpicking (LockPickMenu)
        using XpFn = int(__cdecl*)(int activity, int tier);
        int xp = reinterpret_cast<XpFn>(addr::kGetExperiencePoints)(how == net::LockHow::Hacked ? 2 : 3, tier);
        return xp > 0 && xp < 100000 ? xp : 0;
    }

    bool TakeFirstPick(TESObjectREFR* ref)
    {
        uint8_t* data = LockData(ref);
        if (!data)
            return false;
        auto* picked = reinterpret_cast<uint32_t*>(data + layout::kLockPicked);
        if (*picked)
            return false;
        ++*picked;
        return true;
    }

    TESForm* LockOwner(TESObjectREFR* ref)
    {
        using GetOwnerFn = TESForm*(__thiscall*)(TESObjectREFR* ref);
        TESForm* owner = ref ? reinterpret_cast<GetOwnerFn>(addr::kRefGetOwner)(ref) : nullptr;
        if (!owner || (owner->typeID != kFormType_TESFaction && owner->typeID != kFormType_TESNPC &&
            owner->typeID != kFormType_TESCreature))
            return nullptr;
        return owner;
    }

    bool OwnerIsEvil(TESForm* owner)
    {
        if (!owner)
            return false;
        if (owner->typeID == kFormType_TESFaction)
            return static_cast<TESFaction*>(owner)->IsEvil();
        // the owner's own karma (Actor Value 23 on its record), as the game's alignment bands read it
        float karma = static_cast<TESActorBase*>(owner)->avOwner.Fn_03(23);
        using AlignmentFn = int(__cdecl*)(float karma);
        int alignment = reinterpret_cast<AlignmentFn>(addr::kAlignmentForKarma)(karma);
        return alignment == 2 || alignment == 4;
    }

    int32_t StealingKarma()
    {
        // a Setting: its table, its value, its name; read only once its name says it is the one
        auto* setting = reinterpret_cast<const uint8_t*>(addr::kKarmaModStealing);
        const char* name = *reinterpret_cast<const char* const*>(setting + 8);
        if (!name || std::strcmp(name, "fKarmaModStealing") != 0)
        {
            static bool s_said = false;
            if (!s_said)
                LOG_WARN("Locks: fKarmaModStealing isn't where it should be; no karma for owned locks");
            s_said = true;
            return 0;
        }
        float value = *reinterpret_cast<const float*>(setting + 4);
        return value > -1000 && value < 1000 ? static_cast<int32_t>(value) : 0;
    }

    std::vector<TESObjectREFR*> OwnerWitnesses(TESForm* owner, TESObjectREFR* thief, int* looked, int* theirs)
    {
        std::vector<TESObjectREFR*> out;
        if (looked)
            *looked = 0;
        if (theirs)
            *theirs = 0;
        if (!owner || !thief)
            return out;
        // the game keeps detection and line of sight mostly against its own player (an NPC an arm's length from the
        // friend's character, facing it, says neither), so one awake in the same cell, near and facing it, counts too
        if (!g_detects)
            g_detects = Compile("detects",
                "ref rThief\n"
                "float fAngle\n"
                "Begin Function {rThief}\n"
                "  if GetDead || GetUnconscious || GetSleeping > 0\n"
                "    return\n"
                "  endif\n"
                "  if GetDetected rThief || GetLOS rThief\n"
                "    SetFunctionValue 1\n"
                "    return\n"
                "  endif\n"
                "  set fAngle to GetHeadingAngle rThief\n"
                "  if GetInSameCell rThief && GetDistance rThief <= 1000 && fAngle >= -90 && fAngle <= 90\n"
                "    SetFunctionValue 1\n"
                "  endif\n"
                "End\n");
        if (owner->typeID == kFormType_TESFaction && !g_inFaction)
            g_inFaction = Compile("in faction",
                "ref rFaction\n"
                "Begin Function {rFaction}\n"
                "  SetFunctionValue GetInFaction rFaction\n"
                "End\n");
        if (!g_detects || (owner->typeID == kFormType_TESFaction && !g_inFaction))
            return out;
        std::vector<TESObjectREFR*> actors;
        NearbyActors(actors);
        NVSEArrayVarInterface::Element result;
        for (TESObjectREFR* a : actors)
        {
            if (a == thief || a == Player() || IsDead(a) || !a->baseForm)
                continue;
            bool own = owner->typeID == kFormType_TESFaction ?
                g_scripts->CallFunction(g_inFaction, a, nullptr, &result, 1, owner) && result.GetNumber() != 0 :
                a->baseForm == owner;
            if (looked)
                ++*looked;
            if (own && theirs)
                ++*theirs;
            if (!own)
                continue;
            if (g_scripts->CallFunction(g_detects, a, nullptr, &result, 1, thief) && result.GetNumber() != 0)
            {
                out.push_back(a);
                continue;
            }
            if (!looked)
                continue;
            // why one of theirs didn't count: how far, and how far it was turned from the thief (0 = facing it)
            float dx = thief->posX - a->posX, dy = thief->posY - a->posY, dz = thief->posZ - a->posZ;
            float turned = std::remainder(std::atan2(dx, dy) - a->rotZ, 6.2831853f) * 57.29578f;
            LOG_DEBUG("Locks: %08X of theirs didn't see %08X: %.0f units off, turned %.0f degrees from it, %s cell",
                a->refID, thief->refID, std::sqrt(dx * dx + dy * dy + dz * dz), turned,
                a->parentCell == thief->parentCell ? "same" : "another");
        }
        return out;
    }

    void MarkMinorCrime(TESObjectREFR* witness)
    {
        if (!IsActor(witness))
            return;
        using AddCrimeFn = void(__thiscall*)(TESObjectREFR* actor, int count, bool modReputation);
        reinterpret_cast<AddCrimeFn>(addr::kAddFactionMinorCrime)(witness, 1, true);
    }

    void AttackFor(TESObjectREFR* witness, TESObjectREFR* target)
    {
        if (!g_attack)
            g_attack = Compile("attack for a crime",
                "ref rTarget\n"
                "Begin Function {rTarget}\n"
                "  StartCombat rTarget\n"
                "End\n");
        if (g_attack && witness && target)
            g_scripts->CallFunctionAlt(g_attack, witness, 1, target);
    }

    int GameDaysPassed()
    {
        TESForm* form = LookupForm(ids::kGameDaysPassed);
        return form && form->typeID == kFormType_TESGlobal ? static_cast<int>(static_cast<TESGlobal*>(form)->data) :
            0;
    }

    void NoteLockUse(TESObjectREFR* ref, TESObjectREFR* who)
    {
        if (!ref || !who || who != Player() || !IsLockableRef(ref) || (ref->refID >> 24) == 0xFF)
            return;
        if (GameSaysLocked(ref) <= 0)
            return;
        g_lockUse = {ref->refID, IsTerminalRef(ref), PlayerHasKeyFor(ref), LockTier(ref)};
        g_hasLockUse = true;
    }

    bool TakeLockUse(LockUse& out)
    {
        if (!g_hasLockUse)
            return false;
        out = g_lockUse;
        g_hasLockUse = false;
        return true;
    }

#ifdef NVCOOP_LAB
    std::string LabOpenLock(TESObjectREFR* ref, net::LockHow how)
    {
        if (!ref || !IsLockableRef(ref))
            return "not a door, container or terminal here";
        if ((how == net::LockHow::Hacked) != IsTerminalRef(ref))
            return how == net::LockHow::Hacked ? "not a terminal" : "a terminal: hack it";
        if (GameSaysLocked(ref) <= 0)
            return "not locked here";
        int tier = LockTier(ref);
        NoteLockUse(ref, Player());
        g_labScreenUntil = GetTickCount() + 1000;
        int32_t xp = how == net::LockHow::Hacked || TakeFirstPick(ref) ? LockXp(how, tier) : 0;
        GiveXp(xp);
        SetDoorLocked(ref, false, 0);
        // the screen then uses the lock as our player; a door that leads away would take us with it, so ours only opens
        if (how == net::LockHow::Picked && ref->baseForm->typeID == kFormType_TESObjectDOOR &&
            !ExtraOf(ref, layout::kExtraTeleport))
            SetDoorOpen(ref, true);
        char out[96];
        std::snprintf(out, sizeof(out), "%s %08X (tier %d) for %d XP", how == net::LockHow::Hacked ? "hacked" :
            "picked", ref->refID, tier, xp);
        return out;
    }

    std::string LabFace(TESObjectREFR* ref, TESObjectREFR* to)
    {
        float dx = to->posX - ref->posX, dy = to->posY - ref->posY;
        float degrees = std::atan2(dx, dy) * 57.29578f;
        if (degrees < 0)
            degrees += 360;
        char cmd[48], out[64];
        std::snprintf(cmd, sizeof(cmd), "setangle z %.0f", degrees);
        RunConsoleLine(cmd, ref);
        std::snprintf(out, sizeof(out), "turned to %.0f (%.0f units off)", degrees, std::sqrt(dx * dx + dy * dy));
        return out;
    }

    void LabOwnHit(TESObjectREFR* target, float damage)
    {
        g_myHits.push_back({RefId(target), RefId(Player()), Health(target)});
        ApplyHit(target, Player(), damage);
    }

    bool LabScreenUp()
    {
        return g_labScreenUntil && static_cast<int32_t>(GetTickCount() - g_labScreenUntil) < 0;
    }
#endif
}
