// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // A talking object whose model is gone when its line ends no longer crashes the game (talk_end.cpp)
    void FixTalkEnd();

#ifdef NVCOOP_LAB
    void LabTalkEnd(bool fixed);   // false: as the game does it
    std::string LabTalkEnds();
#endif
}
