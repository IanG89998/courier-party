// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // a list of more than 1,024 entries that gets a smaller buffer on a removal: the game writes past the end of it
    void GuardListShrink();
#ifdef NVCOOP_LAB
    void LabShrinkGuard(bool on);
    // what was refused so far, and how long the list of trees that wait to be hidden is. On the main thread
    std::string LabLists();
    // tests: the game's own removals on lists made for this, with room behind their buffers, so nothing is damaged
    std::string LabListCheck();
#endif
}
