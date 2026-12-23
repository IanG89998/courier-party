// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

class TESObjectREFR;

namespace game
{
    // an NPC given a new idle animation while the old one also plays as its ordinary animation: the game frees the old
    // one and goes on playing it (a crash at FalloutNV.exe+108D9D)
    void GuardFreedIdles();
#ifdef NVCOOP_LAB
    void LabIdleGuard(bool on);
    std::string LabIdles();
    // tests: what an NPC plays now, each as slot:group, and its special idle
    std::string LabIdleSlots(TESObjectREFR* ref);
    // tests: the special idle also plays in the ordinary slot, as when an NPC sits or lies on furniture with that idle
    bool LabShareIdle(TESObjectREFR* ref);
#endif
}
