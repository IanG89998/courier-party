// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace coop
{
    // Quest items are one party's, whoever carries them: a conversation asks for the most that any one player has.
    // Not the sum: a quest that gives its item to every player would then count two where a line wants exactly one.
    struct Holder
    {
        uint8_t player = 0;
        int32_t count = 0;
    };

    inline int32_t MostHeld(int32_t own, const std::vector<Holder>& others)
    {
        for (const Holder& h : others)
            own = (std::max)(own, h.count);
        return own;
    }

    // A conversation takes <count> of an item, <own> of which the player talking has: what the others give, so that
    // no more than <count> go in all. A script that isn't a conversation gives its quest item to every player: when
    // the talker's last ones go, another player's same number is that same gift and goes too, or it would count again.
    inline std::vector<Holder> TakeFromOthers(int32_t count, int32_t own, const std::vector<Holder>& others)
    {
        std::vector<Holder> out;
        int32_t left = count - std::clamp(own, 0, (std::max)(count, 0));
        for (const Holder& h : others)
        {
            if (own > 0 && count >= own && h.count == own)
            {
                out.push_back(h);
                left = (std::max)(0, left - h.count);
                continue;
            }
            int32_t takes = (std::min)(left, h.count);
            if (takes <= 0)
                continue;
            out.push_back({h.player, takes});
            left -= takes;
        }
        return out;
    }
}
