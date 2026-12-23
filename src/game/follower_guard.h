// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // takes NPCs that are gone out of the follower lists the game is about to read
    void GuardFollowerLists();
#ifdef NVCOOP_LAB
    void LabFollowerLists(bool on);   // false: as the game does it
    std::string LabFollowers();
#endif
}
