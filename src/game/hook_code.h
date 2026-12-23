// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace game
{
    // Puts a jump to `to` at the start of a function that begins with `expect`. `original` gets the way to call the
    // function as it was. It is filled in BEFORE the function is changed: another thread can call it at once, and the
    // hook then already needs it (the lab's lock watch called address 0 that way). So it is asked for here and not
    // returned. False, with nothing changed, if the function isn't as expected.
    // The other threads are held while the jump is written, and it waits (up to a second, then false) until none of them
    // stands between the instructions it covers: that one would go on in the middle of the jump.
    bool HookStartAt(uintptr_t function, const uint8_t* expect, size_t length, const void* to, uintptr_t* original);

    // Whoever holds other threads (SuspendThread) has this first: two that hold each other never go on.
    std::mutex& HoldingThreads();

    // Sends the call at `site` to `to` and gives what it called before, or 0 if there is no call. A hook that needs to
    // know what that was takes the form with `original`, for the same reason. Nobody needs to be held: it is one
    // instruction before and after, and its four bytes change at once.
    uintptr_t HookCallAt(uintptr_t site, const void* to, uintptr_t* original);

    template <class Fn>
    bool HookStart(uintptr_t function, const uint8_t* expect, size_t length, const void* to, Fn& original)
    {
        static_assert(sizeof(Fn) == sizeof(uintptr_t));
        return HookStartAt(function, expect, length, to, reinterpret_cast<uintptr_t*>(&original));
    }

    template <class Fn>
    uintptr_t HookCall(uintptr_t site, const void* to, Fn& original)
    {
        static_assert(sizeof(Fn) == sizeof(uintptr_t));
        return HookCallAt(site, to, reinterpret_cast<uintptr_t*>(&original));
    }

    inline uintptr_t HookCall(uintptr_t site, const void* to) { return HookCallAt(site, to, nullptr); }
}
