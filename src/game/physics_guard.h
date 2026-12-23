// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace game
{
    // Lab only, and off until asked for: memory Havok frees is kept back for a while, filled with a pattern. Whoever
    // still writes to it, frees it again or frees a block whose size was overwritten is logged, with who freed it first.
    std::string HoldFreedPhysics(bool on);
    void CheckFreedPhysics(const char* step);
    std::string FreedPhysicsText();
    // for the crash log: which of these values (registers, then the stack) point into memory Havok had freed, and who freed it
    void LogFreedPhysics(const uint32_t* values, int count);
}
