// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    void FixTaskCancel();
#ifdef NVCOOP_LAB
    void LabCancelHold(bool fixed);   // false: as the game does it
    void LabCancelLate(bool late);    // true: distant land's loads are cancelled only once they have begun
    std::string LabCancels();
#endif
}
