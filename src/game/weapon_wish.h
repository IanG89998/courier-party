// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

class TESObjectREFR;

namespace game
{
    // A copy holds its weapon as in its own game. The game here decides about that too: an NPC whose AI package has the
    // "weapon drawn" mark is made to draw each time it has none out (HighProcess's update). The Paladins at Hidden
    // Valley did, and our order to put it away and that one took turns, every 2 s for up to 10 minutes (2026-12-23).
    // So for a copy, what the game wants is left out when it isn't what its own game says.
    void GuardWeaponWish();
    // This copy's weapon should be out or away. Said again each frame: it holds for 2 s
    void WishWeapon(TESObjectREFR* actor, bool out, uint32_t now);
    void WishWeaponIfWished(uint32_t ref, bool out);   // we are about to do that ourselves

#ifdef NVCOOP_LAB
    void LabWeaponWish(bool on);
#endif
}
