// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    // a door set open or shut by a script, or by us as the other game's is, while somebody guards it: the game tells the
    // guard who used it, and crashes as that is nobody (FalloutNV.exe+504010)
    void GuardDoorsUsedByNobody();
#ifdef NVCOOP_LAB
    void LabDoorGuards(bool on);
    std::string LabDoorGuards();   // how often guards were told, and how often there was nobody to tell them of
    // tests: the NPC guards this door from now on, until it is used, as when its guard package begins
    std::string LabGuardDoor(TESObjectREFR* door, TESObjectREFR* guard);
#endif
}
