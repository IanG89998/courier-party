// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace coop
{
    // Copies of the host's NPCs that versions before 2026-12-24 lost and forgot: they are in a friend's saves as living
    // NPCs, and nothing in the save says they are ours. Only what is known to have been lost is taken for one: made while
    // playing, of a kind and in a place where copies were lost over and over, and unknown to the host's game. Anything
    // else stays. (Copies lost since are noted in the save itself.)
    struct LeftoverFacts
    {
        uint32_t ref = 0, base = 0;
        uint32_t space = 0;                     // cell or worldspace
        float x = 0, y = 0;
        bool alive = false, enabled = false;
        bool known = false;        // the host's, a player's character, or a copy we know of
        bool follows = false;      // a companion, or in the player's team
    };

    // Alone or as the host there is no host's game to ask, so only a heap of them counts, and then what is left of it.
    // They go all at once: with some 200 of them loaded in one spot the game crashed within two seconds, in every run.
    constexpr size_t kLeftoverHeap = 5;

    inline bool TakeLeftovers(size_t found, bool friendInGame, bool heapSeen)
    {
        return found > 0 && (friendInGame || heapSeen || found >= kLeftoverHeap);
    }

    inline bool IsLeftoverCopy(const LeftoverFacts& f)
    {
        if ((f.ref >> 24) != 0xFF || !f.alive || !f.enabled || f.known || f.follows)
            return false;
        constexpr uint32_t kMojave = 0x000DA726, kBarkScorpion = 0x000EB401;
        // outside Hidden Valley, where 000F0A7E walks
        int cellX = static_cast<int>(std::floor(f.x / 4096.0f)), cellY = static_cast<int>(std::floor(f.y / 4096.0f));
        return f.space == kMojave && f.base == kBarkScorpion && cellX >= -6 && cellX <= -5 && cellY >= 0 && cellY <= 1;
    }
}
