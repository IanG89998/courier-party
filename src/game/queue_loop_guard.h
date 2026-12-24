// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectCELL;

namespace game
{
    // the physics works off its list of changes that had to wait, while another thread has the world locked again: the
    // game puts each change back on the list and starts over until its stack is full, or for good
    void GuardPhysicsQueue();
#ifdef NVCOOP_LAB
    void LabQueueGuard(bool on);
    std::string LabQueue();
    // tests: takes loose things of the cell out of their physics world and puts them back, all through that list, which
    // is worked off while another thread has the world locked. On the main thread, with the AI threads idle
    std::string LabQueueLocked(const TESObjectCELL* cell);
    std::string LabQueueCheck();   // some frames later: is all of it done
#endif
}
