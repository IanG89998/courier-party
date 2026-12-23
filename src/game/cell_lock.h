// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#ifdef NVCOOP_LAB
#include <string>

namespace game
{
    // each cell's last takings and lettings go of its lock, printed for the locked ones when the game stands still
    void WatchCellLocks();
    void LabCellLocksFrozen();   // from the thread that watches for freezes
    std::string LabCellLocks();
}
#endif
