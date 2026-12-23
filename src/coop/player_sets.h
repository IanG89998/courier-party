// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop
{
    // A quest variable, or a global, that an object's script sets in answer to something a player did to it
    struct PlayerSet
    {
        uint16_t quest = 0;   // the quest's or global's place (from 1) in the script's list of forms
        uint16_t var = 0;     // 0: a global
        uint16_t who = 0;     // the block's own "player", as a place in that list; 0: the block runs for anyone
        bool trigger = false; // stepping into a box; otherwise an item got, dropped, put on or taken off
        bool adds = false;    // counts up or down from what it was, rather than taking a value
        bool operator==(const PlayerSet& o) const
        {
            return quest == o.quest && var == o.var && who == o.who && trigger == o.trigger && adds == o.adds;
        }
    };

    // Read from the script's compiled code. A variable the script also sets when a player steps out of the box is
    // left out: it says where that player is now, which isn't the quest's progress.
    inline std::vector<PlayerSet> SetsByPlayer(const uint8_t* data, size_t size)
    {
        constexpr uint16_t kBegin = 0x10, kSet = 0x15, kRefCall = 0x1C;
        constexpr uint16_t kOnAdd = 3, kOnEquip = 4, kOnUnequip = 5, kOnDrop = 6, kOnTrigger = 24, kOnTriggerEnter = 26,
            kOnTriggerLeave = 27;
        std::vector<PlayerSet> found, leaving;
        if (!data)
            return found;
        auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | (data[at + 1] << 8)); };
        uint16_t block = 0xFFFF, who = 0;
        size_t at = 0;
        while (at + 4 <= size)
        {
            uint16_t op = u16(at);
            if (op == kRefCall)
            {
                at += 4;
                continue;
            }
            size_t length = u16(at + 2), body = at + 4;
            if (body + length > size)
                return {};
            if (op == kBegin && length >= 6)
            {
                // the block's kind, the length of its code (4 bytes), then its argument: a count (2), 'r', a form's place
                block = u16(body);
                who = length >= 11 && data[body + 8] == 'r' ? u16(body + 9) : 0;
            }
            else if (op == kSet && ((length >= 8 && data[body] == 'r' &&
                (data[body + 3] == 's' || data[body + 3] == 'f')) || (length >= 5 && data[body] == 'G')))
            {
                // 'r', the quest's place, 's' or 'f', the variable; or 'G' and the global's place. Then the
                // expression's length (2) and the expression.
                bool global = data[body] == 'G';
                size_t name = global ? 3 : 6;
                PlayerSet set{u16(body + 1), global ? uint16_t{0} : u16(body + 4), who,
                    block == kOnTrigger || block == kOnTriggerEnter, false};
                bool names = false, scales = false;
                for (size_t i = body + name + 2; i < body + length; ++i)
                {
                    names = names || (i + name <= body + length && std::memcmp(data + i, data + body, name) == 0);
                    scales = scales || (data[i] == ' ' && i + 1 < body + length && (data[i + 1] == '*' || data[i + 1] == '/'));
                }
                set.adds = names && !scales;
                if (block == kOnTriggerLeave)
                    leaving.push_back(set);
                else if (set.trigger || block == kOnAdd || block == kOnEquip || block == kOnUnequip || block == kOnDrop)
                {
                    bool have = false;
                    for (const PlayerSet& f : found)
                        have = have || f == set;
                    if (!have)
                        found.push_back(set);
                }
            }
            at = body + length;
        }
        std::vector<PlayerSet> out;
        for (const PlayerSet& f : found)
        {
            bool place = false;
            for (const PlayerSet& l : leaving)
                place = place || (l.quest == f.quest && l.var == f.var);
            if (!place)
                out.push_back(f);
        }
        return at == size ? out : std::vector<PlayerSet>{};
    }

    // The game's clock: the host's alone
    inline bool IsClockGlobal(uint32_t id) { return id >= 0x35 && id <= 0x3A; }

    // Whether the host's game already did what a friend's did: every variable of its own that the object's script
    // changed in the friend's game (its "do once") has that value on the host too. <changed>, <same>: how many.
    inline bool AlreadyDone(size_t changed, size_t same, bool goneThere, bool goneHere)
    {
        return (changed && same == changed) || (goneThere && goneHere);
    }
}
