// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // a model's physics body that one thread copies while another changes how it moves: the game's thread that copies
    // models then stops at an error box nobody sees, and the next loading screen never ends
    void GuardBodyCopies();
#ifdef NVCOOP_LAB
    void LabCopyGuard(bool on);
    // tests: one thread copies a body's settings while this one changes how it moves, for some seconds
    std::string LabCopyRace(int seconds);
    std::string LabCopies();
#endif
}
