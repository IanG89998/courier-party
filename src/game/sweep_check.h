// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // Lab only, and off until asked for. A Havok world keeps its bodies in three sorted lists (hkp3AxisSweep). A ray
    // cast there marks each body in a list as long as the world has bodies: a body's number that is too high makes it
    // write over whatever memory comes next (2026-12-22). This names the call that leaves such a number behind.
    std::string WatchSweeps(bool on);
    void NameSweep(void* physics, const char* name);   // a bhkWorld, and what to call its lists in the log
    std::string SweepText();
}
