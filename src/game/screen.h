// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"

#include <cstdint>
#include <string>
#include <vector>

namespace game
{
    struct ScreenLook
    {
        uint32_t weather = 0, forced = 0;   // the sky's, and the one a script holds (0: none)
        std::vector<uint32_t> effects;      // active, without the weather's own; sorted
    };
    ScreenLook ReadScreen();
    // The host tells what a script put on its screen; a friend standing by the host compares.
    void UpdateScreen(coop::Coop& coop, uint32_t now);
#ifdef NVCOOP_LAB
    std::string LabScreen();   // the screen effects active in our game, and the sky's weather
#endif
}
