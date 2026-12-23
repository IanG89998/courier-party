// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // an object that loads while the player has no cell: the game asks that missing cell for its regions and crashes
    void GuardRegionsWithoutCell();
#ifdef NVCOOP_LAB
    void LabRegionGuard(bool on);
    // tests: asks the game's question once as if the player had no cell; says whether it got to the cell at all
    std::string LabRegionWithoutCell();
    std::string LabRegions();
#endif
}
