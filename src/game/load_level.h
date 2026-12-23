// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // An NPC's saved data is read with the kind of AI it was written with, so the game doesn't lose its place in it.
    void KeepLoadLevel();
#ifdef NVCOOP_LAB
    void LabLoadLevel(bool on);   // off: as the game does it (still counted and told)
    std::string LabLoadLevels();
#endif
}
