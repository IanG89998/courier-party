// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // The list of bodies near water isn't changed while another thread reads it
    void GuardWaterList();
#ifdef NVCOOP_LAB
    // Tests only: who changes the water listener's list of bodies, and whether it happens while the list is being read
    void LabWaterWatch(bool on);
    void LabWaterLock(bool on);   // off: as the game does it
    std::string LabWater();
    std::string LabWaterGuard();  // how often a thread had to wait for another one's reading or change
#endif
}
