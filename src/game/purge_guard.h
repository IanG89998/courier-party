// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // Letting go of unused textures no longer freezes the game while a loading screen is drawn (purge_guard.cpp)
    void GuardTexturePurge();
    bool TexturePurgeGuarded();       // the game's function starts with our hook, so it is still the one we know

#ifdef NVCOOP_LAB
    void LabPurgeGuard(bool fixed);   // false: as the game does it
    std::string LabPurges();
    std::string LabPurgeClash();      // plays the freeze: another thread draws a loading screen. Without the guard it is one
#endif
}
