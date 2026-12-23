// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // Shots that hit at once (bullets, lasers) and flames look for what they hit in the physics world of the cell
    // they are in. The game takes the world of our own player's cell, so in an area we run for a friend no NPC's
    // shot could hit anyone.
    bool InstallShotsInTheirOwnWorld();   // false: the game's code isn't as expected, nothing changed
#ifdef NVCOOP_LAB
    void LabOwnShots(bool own);   // false: as the game does it
    std::string LabShots();
#endif
}
