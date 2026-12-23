// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // a helmet that finished loading after its NPC's body was emptied or the helmet taken off: left out, not a crash
    void GuardLateHelmets();
#ifdef NVCOOP_LAB
    void LabHelmetGuard(bool on);
    // tests: the next helmet to be put on finds its slot "empty", its load "cancelled", or its NPC's body "gone"
    void LabNextHelmet(const std::string& what);
    std::string LabHelmets();
#endif
}
