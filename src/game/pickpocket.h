// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"

#include <string>

class TESObjectREFR;

namespace game
{
    class Npcs;

    // A friend picks a pocket in its own game: the roll is made there, but the victim there is only a copy. What came
    // of it goes to the host's game, whose people react (Doors::Pickpocketed), and the copy raises no alarm.
    bool InstallPickpockets(coop::Coop& coop, Npcs& npcs);

    bool KnockedOut(TESObjectREFR* npc);
    // the game's own planting of a live grenade or mine; false when it can't go there
    bool PlantExplosive(TESObjectREFR* by, TESObjectREFR* victim, uint32_t weapon);
    void WarnThief(TESObjectREFR* victim, TESObjectREFR* thief);
    // as Actor::PickpocketAlarm has the victim attack: without the alarm to bystanders that a script's StartCombat sends
    void AttackThief(TESObjectREFR* victim, TESObjectREFR* thief);

#ifdef NVCOOP_LAB
    // tests: the open item screen moves an item as a click does, with the game's roll: count below 0 takes, above 0 puts
    std::string LabScreenMove(uint32_t item, int count);
#endif
}
