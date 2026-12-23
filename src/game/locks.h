// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <vector>

class TESForm;
class TESObjectREFR;

namespace game
{
    constexpr uint32_t kLockpickMenu = 1014;
    constexpr uint32_t kHackingMenu = 1055;

    bool IsTerminalRef(const TESObjectREFR* ref);
    bool IsLockableRef(const TESObjectREFR* ref);   // a door, container or terminal
    // GetLockLevel: a door's or container's lock level, a terminal's hacking tier (-1 when it is open)
    int LockLevelOf(TESObjectREFR* ref);
    // 0 very easy to 4 very hard, 5 opens only with its key; as the lockpicking and hacking screens reckon it
    int LockTier(TESObjectREFR* ref);
    bool LockNamesKey(const TESObjectREFR* ref);
    bool PlayerHasKeyFor(TESObjectREFR* ref);
    // the XP the game's lockpicking or hacking screen pays for a lock of this tier (0 for a key)
    int32_t LockXp(net::LockHow how, int tier);
    // the lockpicking screen pays a lock's XP only the first time it is picked; true (and marked picked) if this is
    // that first time
    bool TakeFirstPick(TESObjectREFR* ref);

    // an owned lock: the game's own rules for one its player opens (coop::DecideOwnedLock)
    TESForm* LockOwner(TESObjectREFR* ref);
    bool OwnerIsEvil(TESForm* owner);   // as the lockpicking screen reckons it: an evil faction, an evil NPC's karma
    int32_t StealingKarma();   // fKarmaModStealing
    // the owner's people (the NPC, or the faction's members) near the game's player, alive, who detect `thief`
    std::vector<TESObjectREFR*> OwnerWitnesses(TESForm* owner, TESObjectREFR* thief, int* looked = nullptr,
        int* theirs = nullptr);
    // as the game's theft and trespass alarms do: the first witness's factions mark a minor crime (reputation too)
    void MarkMinorCrime(TESObjectREFR* witness);
    void AttackFor(TESObjectREFR* witness, TESObjectREFR* target);
    int GameDaysPassed();

    // our player used something locked (OnActivate): what the lock watch starts from
    struct LockUse
    {
        uint32_t ref = 0;
        bool terminal = false;
        bool hasKey = false;
        int tier = 0;
    };
    void NoteLockUse(TESObjectREFR* ref, TESObjectREFR* who);
    bool TakeLockUse(LockUse& out);
#ifdef NVCOOP_LAB
    // tests: our player picks a lock or hacks a terminal with the result the screen's success gives (no mini-game):
    // XP paid by the game's own table, the lock opened, and the screen seen as up for the lock watch
    std::string LabOpenLock(TESObjectREFR* ref, net::LockHow how);
    // the actor turns its body to face to, as both stand in our game
    std::string LabFace(TESObjectREFR* ref, TESObjectREFR* to);
    // our player hurts an actor, through the same steps as a shot of theirs: noted at the hit, then its loss read
    void LabOwnHit(TESObjectREFR* target, float damage);
    bool LabScreenUp();
#endif
}
