// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>
#include <vector>

class TESObjectREFR;

namespace game
{
    // Lab only (does nothing elsewhere). Two crashes of 2026-12-22 came from Havok's own memory being damaged well
    // before: this looks at its free blocks at each named step, and logs the first step that leaves them damaged.
    void CheckHavokHeap(const char* step);
    std::string HavokHeapText();

    // Lab only: which physics world the bodies under these nodes, and these characters, are in. physics: the bhkWorld
    // they should be in. Logs each one found in another, once.
    std::string CheckPhysicsWorlds(void* physics, const std::vector<void*>& nodes, const std::vector<TESObjectREFR*>& actors);
}
