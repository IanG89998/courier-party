// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#ifdef NVCOOP_LAB
#include <cstdint>
#include <string>

namespace game
{
    void LabPhysicsWatch(bool on);
    std::string LabPhysics();
    std::string LabPairs(uint32_t ref);
    std::string LabJumps(uint32_t ref);
}
#endif
