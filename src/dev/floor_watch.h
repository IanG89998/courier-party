// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace dev
{
#ifdef NVCOOP_LAB
    // For the first seconds after the host's game attaches a friend's interior: under everybody in it, frame by frame, is
    // there a floor in that interior's own physics world, and has the person a body in it? A log line at every change.
    void WatchFloors(bool on);
    void LookAtFloors(uint32_t now);   // on the main thread, each frame, right after the interiors are attached
    std::string FloorsText();
    // everything that doesn't move in such an interior is kept out of its physics world this long after the attach (0: not)
    void HoldFloors(uint32_t ms);
#endif
}
