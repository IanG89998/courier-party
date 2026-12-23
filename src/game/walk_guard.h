// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    // an NPC that has a path while the part that walks it has none: its next step crashed the game (walk_guard.cpp)
    void GuardWalks();
    // where an NPC is on its path, for the log
    std::string WalkText(TESObjectREFR* ref);
#ifdef NVCOOP_LAB
    void LabWalkGuard(bool on);
    std::string LabWalks();
    // tests: takes the path from the part that walks it, as the game does to the dead. Not while the AI threads run
    bool LabEmptyWalk(TESObjectREFR* ref);
#endif
}
