// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <cstring>

namespace coop
{
    // A script's line "Bot04.MoveTo X" is compiled as 1C 00, the caller's number in the script's list of references (from 1),
    // the command's number, its arguments' length, and the arguments, where the command starts reading. 0: a line without
    // a caller.
    inline uint16_t LineCaller(const uint8_t* data, uint32_t argumentsAt)
    {
        if (!data || argumentsAt < 8 || data[argumentsAt - 8] != 0x1C || data[argumentsAt - 7] != 0)
            return 0;
        uint16_t index;
        std::memcpy(&index, data + argumentsAt - 6, sizeof(index));
        return index;
    }

    // The gates between the parts of the Strip, where the game's files put them (FalloutNV.esm, WastelandNV's Strip)
    struct GateDoor { uint32_t ref; float x, y, z; };
    inline constexpr uint32_t kGateDoorWorld = 0x0013B308;
    inline constexpr GateDoor kGateDoors[] = {{0x0016A14D, -36.686f, 5284.483f, 1009.823f},
        {0x0016A14E, -33.144f, 4656.207f, 1011.290f}, {0x0016A14F, -26.503f, -836.405f, 1019.015f},
        {0x0016A150, -71.919f, -1615.023f, 1002.282f}};
    inline bool IsGateMoved(const GateDoor& door, float x, float y, float z)
    {
        float dx = x - door.x, dy = y - door.y, dz = z - door.z;
        return !(dx * dx + dy * dy + dz * dz < 16.0f);
    }
}
