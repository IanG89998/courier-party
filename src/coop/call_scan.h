// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace coop
{
    // Where the one direct call (E8 rel32) to target sits in code that starts at address at: its offset in code, or -1
    // when there is none or more than one (then the code isn't what we expect and nothing should be patched).
    inline long FindOnlyCall(const uint8_t* code, size_t length, uintptr_t at, uintptr_t target)
    {
        long found = -1;
        for (size_t i = 0; i + 5 <= length; ++i)
        {
            if (code[i] != 0xE8)
                continue;
            int32_t rel;
            std::memcpy(&rel, code + i + 1, 4);
            if (static_cast<uintptr_t>(at + i + 5 + rel) != target)
                continue;
            if (found >= 0)
                return -1;
            found = static_cast<long>(i);
        }
        return found;
    }
}
