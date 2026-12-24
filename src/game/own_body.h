// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace game
{
    // Our own character isn't on the screen for a second: what its models are then goes to the log. Changes nothing
    void NoteOwnBody(uint32_t now);
#ifdef NVCOOP_LAB
    void LabHideOwnBody(bool on);   // tests: both models switched off, each frame
#endif
}
