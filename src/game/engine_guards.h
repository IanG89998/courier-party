// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace game
{
    // Three places where the game itself uses something that can be gone. From Sufficingpit29's fork
    // (https://github.com/Sufficingpit29/NewVegasCoop, bef2f0b)
    void InstallEngineGuards();
    void LogEngineGuards(uint32_t now);   // once a minute at most, and only when a guard was needed
}
