// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace coop
{
    // A living NPC's items (a companion's, or a pickpocket's victim's) are only right in a friend's game once the host
    // has said what it holds. The game's ask to open its screen is put off until then, and we open it ourselves.
    class ItemScreen
    {
    public:
        static constexpr uint32_t kAnswerMs = 3000;   // no answer by then: the screen doesn't open
        static constexpr uint32_t kOpenMs = 2000;

        enum class Do { Nothing, AskHost, Match, Open, GiveUp, Drop };

        // the game wants to open ref's screen: may it, now?
        bool MayOpen(uint32_t ref, int mode, uint32_t now)
        {
            if (m_state == State::Ready && ref == m_ref)
                return true;
            if (m_state == State::Waiting && ref == m_ref)
                return false;
            m_state = State::Waiting;
            m_ref = ref;
            m_mode = mode;
            m_since = now;
            m_hostAsked = m_openAsked = false;
            return false;
        }

        // each frame: answered = the host's contents of Ref() are here, openRef = whose screen is open
        Do Step(uint32_t now, bool answered, uint32_t openRef)
        {
            if (m_state == State::Waiting)
            {
                if (!m_hostAsked)
                {
                    m_hostAsked = true;
                    return Do::AskHost;
                }
                if (answered)
                {
                    m_state = State::Ready;
                    m_since = now;
                    return Do::Match;
                }
                if (now - m_since < kAnswerMs)
                    return Do::Nothing;
                m_state = State::None;
                return Do::GiveUp;
            }
            if (m_state != State::Ready)
                return Do::Nothing;
            if (openRef == m_ref)
            {
                m_state = State::None;
                return Do::Nothing;
            }
            if (!m_openAsked)
            {
                m_openAsked = true;
                return Do::Open;
            }
            if (now - m_since < kOpenMs)
                return Do::Nothing;
            m_state = State::None;
            return Do::Drop;
        }

        bool Busy() const { return m_state == State::Waiting || m_state == State::Ready; }
        uint32_t Ref() const { return m_ref; }
        int Mode() const { return m_mode; }
        void Reset() { *this = ItemScreen(); }

    private:
        enum class State { None, Waiting, Ready };
        State m_state = State::None;
        uint32_t m_ref = 0;
        int m_mode = 0;
        uint32_t m_since = 0;
        bool m_hostAsked = false, m_openAsked = false;
    };
}
