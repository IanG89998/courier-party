// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace dev
{
    // Tests: notes everything made in video memory only, and who made it. DirectX refuses to reset a lost device while
    // any of it is left. Call before the game makes its device.
    void WatchVideoMemory();
    void LogVideoMemoryLeft();
    // Lab only, breaks the game's own pointers: does DirectX take a reset once the queries are gone?
}
