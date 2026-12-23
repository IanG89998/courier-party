// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace game
{
    // Lab only, and off until asked for: the same as physics_guard.h for the game's own heap. What the game frees is kept
    // back for a while. "on": filled with a pattern that leads nowhere, so whoever still uses it crashes at once, and the
    // crash log says who freed it. "keep": left as it was, so nothing changes for whoever still reads it; only a write
    // into it is reported.
    std::string HoldFreedHeap(const std::string& how);
    // The occlusion planes in the outdoor scene's list (BSPortalGraph): one freed while it is still listed is reported, with
    // who listed it and who took it off. unlist: it is taken off the list then, to see what else goes wrong.
    std::string WatchPlanes(bool unlist);
    void CheckFreedHeap();   // once a frame: a part of what is held
    std::string FreedHeapText();
    // for the crash log: which of these values (registers, then the stack) point into memory the game had freed
    void LogFreedHeap(const uint32_t* values, int count);
}
