// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <map>
#include <vector>

namespace coop
{
    constexpr uint32_t kDoorUseWaitMs = 2000;
    constexpr size_t kMaxKnownDoors = 512;

    // From LoAlCo's fork (https://github.com/LoAlCo/NewVegasCoop, 9f06e2a), with the level added.
    // What a door shares. One that leads to another area isn't open or closed for anyone else: nobody sees through it,
    // its open flag is kept in each player's save, telling the game to close it doesn't change the flag, and
    // setting it open overflows the game's stack (seen in the lab, door 000A23C1). A level
    // counts only while locked: the game keeps an unlocked door's old level, which nothing here can take off. Sharing
    // either had the friend's game set the same door again at every look.
    inline net::DoorState SharedDoor(uint32_t ref, bool open, bool leadsAway, bool locked, uint8_t level)
    {
        net::DoorState s;
        s.ref = ref;
        s.flags = static_cast<uint8_t>((open && !leadsAway ? net::kDoorOpen : 0) | (locked ? net::kDoorLocked : 0));
        s.lockLevel = locked ? level : 0;
        return s;
    }

    struct LocalDoor
    {
        net::DoorState state;
        bool nearMe = false;
    };

    class FriendDoors
    {
    public:
        void Heard(const net::DoorState& host);
        std::vector<net::DoorState> Observe(uint32_t now, const std::vector<LocalDoor>& local,
            std::vector<net::DoorState>& uses);
        void Clear() { m_doors.clear(); }
        size_t Known() const { return m_doors.size(); }

    private:
        struct Door
        {
            net::DoorState host, last;
            bool heard = false, seen = false, nearBefore = false;
            uint32_t waitUntil = 0;
        };
        std::map<uint32_t, Door> m_doors;
    };
}
