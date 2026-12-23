// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace game
{
    void GuardLoadedScripts();
#ifdef NVCOOP_LAB
    void LabLoadedScriptsGuard(bool on);   // off: as the game does it, still counted
    std::string LabLoadedScripts();
#endif
}
