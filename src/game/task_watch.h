// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#ifdef NVCOOP_LAB
#include <string>

namespace game
{
    void LabTaskWatch(bool on);
    std::string LabTasks();
}
#endif
