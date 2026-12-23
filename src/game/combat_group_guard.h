// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // a combat group is kept while an NPC's combat still points at it: the game deletes it as soon as it has no members;
    // and an NPC loaded with a combat whose group is gone gets a new one, as does one that goes on fighting without it
    void GuardCombatGroups();
#ifdef NVCOOP_LAB
    void LabCombatGroupGuard(bool on);
    std::string LabEmptyCombatGroup();   // tests: takes all members out of the group of one NPC near us that fights
    std::string LabCombatGroups();
    void LabCombatGroupGone();   // tests: the next NPC loaded with a combat finds its group gone
    void LabCombatGroupGoneAtEnd();   // tests: the same for the next fight that ends
    std::string LabCombatGroupGoneForTarget();   // tests: the same for one NPC's fight that is to lose a target
#endif
}
