// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace dev
{
    // Where our game's address space goes ("labmem"): free and the largest free blocks, reserved and in use by kind,
    // the textures the game holds, and the cells it keeps in its two buffers. Main thread only; takes some ms.
    std::string MemoryText();

    // What the memory in use is made of ("labcounts"), to compare two moments and see what grew: the forms by type (and
    // those made while playing), the Windows heaps, and the biggest private allocations with what is in use of each.
    // Main thread only; takes some ms
    std::string CountsText();

    // The game's own ways to free what isn't in use ("labpurge <what>"), each on its own: textures (textures nothing
    // uses), models (released objects, models nothing uses), cells (every cell kept in the buffers, as the console's
    // PurgeCellBuffers)
    std::string Purge(const std::string& what);

    // "labdevice lose": the graphics device plays lost for some frames and then wants a reset, as after an alt-tab out
    // of full screen; "labdevice": how the resets went, and whether the device is a D3D9Ex one
    std::string LoseDevice(bool lose);

    // "labfill <MB>": holds this much of our address space, in 8 MB blocks taken from the top, so that the game runs
    // near the limit as it would with a bigger mod list; 0 gives it all back
    std::string HoldMemory(unsigned mb);
}
