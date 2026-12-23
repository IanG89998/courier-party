// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    void GuardMoveWithoutController();
#ifdef NVCOOP_LAB
    void LabMoveGuard(bool on);   // false: as the game does it
    std::string LabMoves();
    std::string LabTakeController(TESObjectREFR* actor);   // tests: the state the crash needs
#endif
}
