// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

class TESObjectREFR;

namespace game
{
    // A friend's game: our copies of the host's NPCs don't leave through doors by themselves
    bool InstallCopyDoors();
    uint32_t CopyDoorsStopped();
#ifdef NVCOOP_LAB
    void LabCopyDoors(bool leave);   // they do, as before
    void LabUseDoor(uint32_t doorId, TESObjectREFR* who);   // as its own AI does
#endif
}
