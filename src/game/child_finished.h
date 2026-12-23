// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    void FixChildFinished();
#ifdef NVCOOP_LAB
    void LabChildFinished(bool fixed);   // false: as the game does it
    void LabChildSlow(int ms);           // tests: a parent takes this long to hear that a child is done
    std::string LabChildren();
#endif
}
