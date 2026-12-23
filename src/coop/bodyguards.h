// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <array>
#include <cstdint>

namespace coop
{
    // Freeside's bodyguards for hire work for "the player" and end the job when that player is in none of Freeside's
    // worlds and not indoors: a friend's guard left at once while the host was elsewhere, the caps gone. The host's
    // game keeps one for the friend who hired it, by the game's own rule, with the friend as the player.
    constexpr uint32_t kGuardHiredVar = 1;   // of each guard's own script
    constexpr uint32_t kFreesideQuest = 0x0010E195, kGuardsNowVar = 43;   // VFreeformFreeside.HaveBodyguardNow

    struct Bodyguard { uint32_t ref, hireLine, sendOffLine; };
    constexpr std::array<Bodyguard, 5> kBodyguards = {{
        {0x0010E70A, 0x0010E6D8, 0x0015BC4C},
        {0x0010E70B, 0x0010E6DA, 0x0015BC52},
        {0x0010E70C, 0x0010E6DC, 0x0015BC42},
        {0x0013EF07, 0x0015BC2E, 0x0015BC43},   // the King's, east gate
        {0x0013EF08, 0x0015BC5F, 0x0015BC3F},   // the King's, north gate
    }};

    // Orris is one too, but his walk is a quest's: he leads the host, and the areas on his way look for the host. So he
    // takes everyone (both_gate.h). If the host doesn't come he is as after the game's own "hire him again".
    constexpr uint32_t kOrris = 0x00115C60, kOrrisHireLine = 0x00115C2C, kOrrisQuest = 0x0010E196;
    constexpr int16_t kOrrisPrice = 200;
    constexpr uint32_t kOrrisWalkObjective = 20, kOrrisAgainObjective = 26;
    struct OrrisThug { uint32_t ref, home; };
    constexpr std::array<OrrisThug, 4> kOrrisThugs = {{{0x00118A9A, 0x0017B756}, {0x00118A9B, 0x0017B757},
        {0x00118A99, 0x0017B758}, {0x00118A98, 0x0017B759}}};

    struct GuardLine { uint32_t ref = 0; bool hired = false; };
    // ref 0: the line neither hires nor sends off a guard
    constexpr GuardLine GuardLineOf(uint32_t line)
    {
        for (const Bodyguard& g : kBodyguards)
            if (line == g.hireLine || line == g.sendOffLine)
                return {g.ref, line == g.hireLine};
        return {};
    }

    constexpr bool GuardStays(uint32_t space, bool indoors)
    {
        return indoors || space == 0x0012D94D || space == 0x0010BEEA || space == 0x0012D94E;
    }
}
