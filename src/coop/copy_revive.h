// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// The revive guards (made copies remade, Resurrect only with the AI threads idle, three tries) are from
// Sufficingpit29's pull request #12 (https://github.com/Zyrcxies/NewVegasCoop/pull/12).

#pragma once

#include <cstdint>

namespace coop
{
    // A copy dead in our game while the host's is alive. Bringing it back with Resurrect while the game's AI
    // threads run, or on a copy we made, crashed the friend's game.
    class CopyRevive
    {
    public:
        static constexpr uint32_t kFirstAfterMs = 2000;
        static constexpr uint32_t kAgainMs = 3000;
        static constexpr int kMaxTries = 3;
        enum class Do
        {
            Nothing,
            Remake,      // a copy we made: park it and make a new one
            Resurrect,
            SwitchOff,   // tries used up: switch ours off and make a copy of the host's
            GiveUp,      // tries used up and ours can't be switched off (persistent): left dead
        };
        Do Step(uint32_t now, bool made, bool canSwitchOff, bool inventoryOpen, bool aiRunning)
        {
            if (!m_seen)
            {
                m_seen = true;
                m_at = now;
                return Do::Nothing;
            }
            if (now - m_at < (m_tries ? kAgainMs : kFirstAfterMs) || inventoryOpen)
                return Do::Nothing;
            if (made)
                return Do::Remake;
            if (m_tries >= kMaxTries)
            {
                if (canSwitchOff)
                    return Do::SwitchOff;
                if (m_gaveUp)
                    return Do::Nothing;
                m_gaveUp = true;
                return Do::GiveUp;
            }
            if (aiRunning)
                return Do::Nothing;
            ++m_tries;
            m_at = now;
            return Do::Resurrect;
        }
        int Tries() const { return m_tries; }

    private:
        uint32_t m_at = 0;
        int m_tries = 0;
        bool m_seen = false;
        bool m_gaveUp = false;
    };
}
