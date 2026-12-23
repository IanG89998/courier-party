// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace game
{
    void GuardSwimTable();
    // How often a position went past the game's own five places: each would have broken the lock behind them. Looked at
    // once a frame, for the log.
    uint32_t SwimTableOverruns();
}
