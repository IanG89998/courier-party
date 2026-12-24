// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

// The game's growing list (BSSimpleArray), and when it gets a smaller buffer on a removal. See game/list_shrink_guard.cpp.
namespace coop
{
    // how many entries the smaller buffer has (the game's 0x869600)
    constexpr uint32_t ShrunkCapacity(uint32_t capacity)
    {
        return capacity > 0x800 ? capacity - 0x400 : capacity / 2;
    }

    // the game's own answer (0x6F3170). Between 1,025 and 2,047 its subtraction goes below zero, so any list may shrink
    constexpr bool GameShrinksList(uint32_t size, uint32_t capacity)
    {
        return capacity > 0x400 ? size <= capacity - 0x800 : size <= capacity / 4;
    }

    // The game's removal copies the entries before the removed one, and then, behind them, as many as the whole list has
    // less the removed ones. So up to twice the list's size is written, and that has to fit too.
    constexpr bool ListMayShrink(uint32_t size, uint32_t capacity)
    {
        return GameShrinksList(size, capacity) && size <= ShrunkCapacity(capacity) / 2;
    }
}
