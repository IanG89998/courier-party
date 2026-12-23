// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/activator_uses.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace coop
{
    constexpr uint16_t kBlockOnTriggerEnter = 26;
    constexpr uint16_t kBlockOnTriggerLeave = 27;
    constexpr uint16_t kOpGetQuestRunning = 0x1038;
    constexpr uint16_t kOpGetQuestCompleted = 0x1222;

    // An area that acts on whoever steps in and out of it: a screen effect it starts is that player's alone
    inline bool IsAreaScript(const uint8_t* data, size_t size)
    {
        return ScriptHasBlock(data, size, kBlockOnTriggerEnter) && ScriptHasBlock(data, size, kBlockOnTriggerLeave);
    }

    // The quests whose running or completed state a trigger's script asks for, as indexes (from 1) into the script's
    // list of forms. Only for a script that acts both when someone steps in and when they step out: with the quest
    // started or ended in between, its two halves disagree about them (the Nellis artillery shells its target for ever)
    inline std::vector<uint16_t> TriggerQuestTests(const uint8_t* data, size_t size)
    {
        std::vector<uint16_t> out;
        if (!IsAreaScript(data, size))
            return out;
        auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | (data[at + 1] << 8)); };
        // in an expression: 'X', the command, the length of its arguments (5), one argument, 'r', the form's index
        for (size_t at = 0; at + 10 <= size; ++at)
        {
            if (data[at] != 'X' || (u16(at + 1) != kOpGetQuestRunning && u16(at + 1) != kOpGetQuestCompleted) ||
                u16(at + 3) != 5 || u16(at + 5) != 1 || data[at + 7] != 'r')
                continue;
            uint16_t form = u16(at + 8);
            if (form && std::find(out.begin(), out.end(), form) == out.end())
                out.push_back(form);
        }
        return out;
    }
}
