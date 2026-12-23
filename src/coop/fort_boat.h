// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cmath>
#include <cstdint>

namespace coop
{
    // The boat between Cottonwood Cove and the Fort is a quest whose script moves "the player" to the other end: in the
    // host's game that is the host, whoever asked for it. It goes with the one who took it, and nobody else.
    class FortBoat
    {
    public:
        static constexpr uint32_t kQuest = 0x001672BD, kScript = 0x001672C8;
        static constexpr uint32_t kFortEnd = 0x00129539, kCoveEnd = 0x00139B67;   // where it puts the player
        static constexpr uint32_t kFerryman = 0x0012FCB4;

        static constexpr bool IsEnd(uint32_t ref) { return ref == kFortEnd || ref == kCoveEnd; }
        // Where an end is, written down: the game doesn't say (no cell) while nobody is near it
        struct Spot { uint32_t space; float x, y; };
        static constexpr Spot SpotOf(uint32_t end)
        {
            return end == kFortEnd ? Spot{0x000DA726, 95607, 38331} : Spot{0x000DA726, 67946, -91758};
        }

        // player: who took it, 0 for the host. x, y: where they are; it goes to the other end.
        void Taken(uint8_t player, float x, float y)
        {
            m_player = player;
            constexpr Spot cove = SpotOf(kCoveEnd), fort = SpotOf(kFortEnd);
            m_fromCove = std::hypot(x - cove.x, y - cove.y) < std::hypot(x - fort.x, y - fort.y);
        }
        uint8_t Player() const { return m_player; }
        bool FromCove() const { return m_fromCove; }
        // A companion goes along with the player it follows (0: the host). The ferryman always goes.
        bool GoesAlong(uint32_t actor, uint8_t leader) const { return actor == kFerryman || leader == m_player; }

    private:
        uint8_t m_player = 0;
        bool m_fromCove = true;
    };
}
