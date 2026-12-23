// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // People near a far friend with no navmesh and no floor loaded stay at their height
    void HoldPeopleUp();
    // Main thread, before an outdoor cell is loaded: the navmeshes the game is about to throw away go now
    void ThrowNavMeshesAway();
#ifdef NVCOOP_LAB
    // on, off (as the game does it), throwonly (nobody is held), nothrow (navmeshes are thrown away when the game gets to it), nomap (nobody near a far friend has a navmesh), edge (that, and the cells round them
    // count as not loaded), or a character: where it is
    std::string LabHoldUp(const std::string& what);
#endif
}
