// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

// An object deleted late leaves the form list as it is for a newer object with its ID: form_ids.cpp
namespace game
{
    bool InstallFormIdGuard();
    void LabFormIdGuard(bool on);   // false: as the game does it
    std::string FormIdGuardText();
}
