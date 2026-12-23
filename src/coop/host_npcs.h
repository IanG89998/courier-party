// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>

// In a friend's game, what may happen to an NPC the host's game runs: the host decides its health and its death.
namespace coop
{
    struct HostNpcFacts
    {
        bool friendGame = false;
        bool hostRuns = false;     // the host's game shares it with us
        bool companion = false;    // a companion here, shared or not
        bool deadOnHost = false;
        bool modsOwn = false;      // the mod sets it to the host's state
        bool byOurPlayer = false;
    };

    // Damage and deaths. Our own player's hits show at once and are sent to the host, except on companions, where
    // the host ignores them. Everything else (explosions, other NPCs, scripts) is the host's to deal.
    inline bool HurtHere(const HostNpcFacts& f)
    {
        if (!f.friendGame || f.modsOwn || f.deadOnHost || !(f.hostRuns || f.companion))
            return true;
        return f.byOurPlayer && !f.companion;
    }

    // Its OnDeath and OnMurder blocks wait until the host says it is dead
    inline bool DeathEventNow(const HostNpcFacts& f)
    {
        return !f.friendGame || f.deadOnHost || !(f.hostRuns || f.companion);
    }

    // The block type (Begin's event number) a compiled script's offset is in, or -1
    inline int ScriptBlockAt(const uint8_t* data, size_t size, size_t offset)
    {
        if (!data || offset >= size)
            return -1;
        auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | (data[at + 1] << 8)); };
        int block = -1;
        size_t at = 0;
        while (at + 4 <= size && at <= offset)
        {
            uint16_t op = u16(at);
            if (op == 0x1C)   // a reference's index before its command
            {
                at += 4;
                continue;
            }
            size_t next = at + 4 + u16(at + 2);
            if (op == 0x10 && at + 6 <= size)
                block = u16(at + 4);
            else if (op == 0x11)
                block = -1;
            if (offset < next)
                return block;
            at = next;
        }
        return -1;
    }
}
