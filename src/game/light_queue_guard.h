// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // objects waiting for new light are let go only after the game has let go of their list's lock
    void GuardLightQueue();
#ifdef NVCOOP_LAB
    void LabLightQueueGuard(bool on);
    void LabLightQueueClash(bool on);   // tests: a thread takes the physics lock and then the list's, over and over
    std::string LabLightQueue();
#endif
}
