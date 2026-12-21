// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace game
{
    bool InstallLoadedItemGuard();
    uint32_t LoadedItemsDropped();

    // While a save loads, the game looks up each saved form's ID and clears what it finds there when it doesn't fit.
    // It has found a co-op character it had already freed (FalloutNV.exe+44A931); such a form is left alone and its
    // stale entry dropped, so the game makes the saved one afresh.
    bool InstallFreedFormGuard();
    uint32_t FreedFormsSkipped();
}
