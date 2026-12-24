// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace game
{
    bool InstallLoadedItemGuard();
    uint32_t LoadedItemsDropped();

    // While a save loads, the game looks up each saved form's ID and clears what it finds there when it doesn't fit.
    // It has found a co-op character it had already freed (FalloutNV.exe+44A931); such a form is left alone and its
    // stale entry dropped, so the game makes the saved one afresh.
    bool InstallFreedFormGuard();
    uint32_t FreedFormsSkipped();
    bool InstallLoadDeleteFix();   // an object that a load deletes leaves its cell while it is still whole
    std::string LabFreedForms();   // lab builds only: frees a few forms and says whether the guard knows it
}
