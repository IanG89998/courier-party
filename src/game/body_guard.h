// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // characters left behind when the player jumps: the game could free their models before the bodies that point at them
    // (crashes at FalloutNV.exe+B6CF9)
    void GuardLeftBodies();
#ifdef NVCOOP_LAB
    void LabBodyGuard(bool on);
    // tests: the next emptying of the lists that has bodies and models in it finds the model loader busy
    void LabLoaderBusy();
    std::string LabBodies();
#endif
}
