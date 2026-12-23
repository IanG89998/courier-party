// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace dev
{
    // Tests: who holds the address space. "labowners": every allocation put with its holder (Windows heaps, New Vegas Heap
    // Replacer, thread stacks, the lab's own filler, the rest), in KB of address space and KB in use. Main thread only;
    // walks every heap, so it takes some tens of ms.
    std::string OwnersText();

    // "labheap on": from now on notes each block of a Windows heap, and each address range taken directly, with the DLL
    // it was made for. Can't be switched off again; everything gets a little slower.
    std::string WatchHeaps();
    // "labheap": what was made since then and is still held, by DLL, and the places in the code that hold most.
    std::string HeapsText();
}
