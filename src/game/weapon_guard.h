// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // two threads that give one NPC a weapon at the same moment: one throws away the list of files the other still fills
    // (a crash at FalloutNV.exe+83D6CF)
    void GuardWeaponChanges();
#ifdef NVCOOP_LAB
    void LabWeaponGuard(bool on);
    // tests: the files of each weapon are asked for this many ms late, and while another thread is at it the main thread
    // gives the same NPC (one of these) the same weapon, as the game's own equipment queue does. 0: neither.
    void LabWeaponSlow(int ms, const char* refs);
    void LabWeaponFrame();
    std::string LabWeapons();
#endif
}
