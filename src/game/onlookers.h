// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

class TESObjectREFR;
namespace coop { class Coop; }

namespace game
{
    class StandIns;

    // While "the player" fights, the game makes an onlooker of everyone near on every look around: they step back and
    // watch, unless they would help either side. For anyone else it does that only in the moment somebody first notices
    // them, so people who leave the host alone joined every fight against a friend. The host's game now takes the same
    // step for a friend's character. It leaves out companions and hired guards.
    bool InstallOnlookers();

    // Someone in a conversation, with another NPC too, starts a fight by script only with the player. A friend's hits
    // start one that way, so they were ignored. A friend's character now counts there as the player does.
    bool InstallFightsInTalks();
#ifdef NVCOOP_LAB
    bool LabInTalk(TESObjectREFR* actor);   // the game's own check of that
#endif
    void UpdateOnlookers(coop::Coop& coop, const StandIns& standIns, uint32_t now);   // the host's
}
