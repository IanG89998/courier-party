// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // an object that changes cell while its loaded model is put in the world: its first cell isn't left locked
    void GuardAttachCellLock();
#ifdef NVCOOP_LAB
    void LabAttachCellLock(bool on);
    std::string LabAttachCellLock();
#endif
}
