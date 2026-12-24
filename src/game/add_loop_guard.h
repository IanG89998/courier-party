// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    // a linked body (a sentry turret's) put in a physics world that is locked just then: the game adds it again and
    // again until its stack is full
    void GuardBodyAdds();
#ifdef NVCOOP_LAB
    void LabAddGuard(bool on);
    std::string LabAdds();
    // tests: takes each body of the reference that has something linked to it out of its physics world, and puts it back
    // while that world is locked. On the main thread, with the AI threads idle
    std::string LabAddLocked(TESObjectREFR* ref);
#endif
}
