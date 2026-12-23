// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/disguise.h"
#include "game/game.h"

#include <cstddef>
#include <cstdint>
#include <vector>

class TESObjectREFR;

namespace game
{
    // Friends' characters are judged by the faction armour their own player wears, our player by ours (coop/disguise.h)
    bool InstallDisguises();

    // which disguise these worn items make (coop::kDisguise...)
    uint32_t DisguiseOf(const std::vector<uint32_t>& worn);

    // this NPC's factions are friends of theirs, by what they wear
    bool OnTheirSide(TESObjectREFR* npc, TESObjectREFR* who);

    // seenThrough: the NPCs its disguise doesn't fool
    struct Disguised { TESObjectREFR* ref; uint32_t disguise; const std::vector<uint32_t>* seenThrough; };
    void SetDisguises(const Disguised* of, size_t count);

    // the officers and dogs near this disguised friend's character that aren't in already (kSeeThroughDistance)
    std::vector<uint32_t> NewlySeenThrough(TESObjectREFR* who, const std::vector<uint32_t>& already);

    // An officer or dog who sees through it raises the alarm once they fight the character, as the game's own scripts do,
    // for as long as it's worn: those it fooled who see the character then aren't fooled any more. alarmed: the
    // disguises it was raised about so far.
    std::vector<uint32_t> Alarmed(TESObjectREFR* who, uint32_t disguise, const std::vector<uint32_t>& seenThrough,
        uint32_t& alarmed);

    // Our player's reputations as they are without the disguise. The armour's script clears them while it's worn.
    std::vector<ReputationInfo> ReadTrueReputations();
    // our player wears faction armour and its script has cleared this reputation for now
    bool ReputationHidden(uint32_t reputation);
}
