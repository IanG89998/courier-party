// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <map>
#include <string>

namespace coop
{
    // An NPC a friend holds that isn't there for the host's players: switched off, or dead with its body cleaned up or
    // in a place that isn't loaded or run. A loaded body the host's game runs isn't "gone": it is shared as dead a moment
    // later. Nor is one there that the host's game doesn't have at all while it runs the place: its levelled list gave
    // nothing there, or its body was cleaned up (the ants and cazadores of 2026-12-23, seen by the friend alone).
    inline bool GoneForHost(const net::NpcSpot& s)
    {
        if (!(s.state & net::kSpotExists))
            return (s.state & net::kSpotHereRun) != 0;
        return (s.state & net::kSpotOff) || ((s.state & net::kSpotDead) &&
            (s.state & (net::kSpotLoaded | net::kSpotRun)) != (net::kSpotLoaded | net::kSpotRun));
    }

    // The host's answer about an NPC a friend holds still, in words for both logs.
    inline std::string SpotText(const net::NpcSpot& s)
    {
        if (!(s.state & net::kSpotExists))
            return s.state & net::kSpotHereRun ? "not there, though its cell is loaded" : "not loaded there (its cell isn't)";
        std::string text = s.state & net::kSpotOff ? "switched off" : s.state & net::kSpotDead ? "dead" : "alive";
        if ((s.state & net::kSpotOff) && (s.state & net::kSpotDead))
            text += " and dead";
        text += s.state & net::kSpotLoaded ? ", loaded" : ", no 3D";
        text += s.state & net::kSpotRun ? ", run there" : ", not run there";
        return text;
    }

    // When a friend is told that the host's game isn't running the area they are in (another outdoor area, or the
    // host's game is short of memory), so the NPCs there stand still. Fed with the host's answers about held NPCs, so
    // nothing is said where there is no one to stand still. Not at the first answer in a place: the cells around a
    // friend who has just arrived take the host's game some seconds. Each place is said once in kAgainMs.
    class AwayNotice
    {
    public:
        enum class Say { Nothing, NotRun, RunAgain };
        static constexpr uint32_t kSureMs = 4000, kAgainMs = 120000, kForgetMs = 25000;
        Say Heard(bool run, uint32_t now, uint32_t place)
        {
            if (place != m_place)
                m_since = 0;
            m_place = place;
            m_heardAt = now;
            m_heard = true;
            if (run)
            {
                bool said = m_saidAt.contains(place);
                m_since = 0;
                m_saidAt.clear();
                return said ? Say::RunAgain : Say::Nothing;
            }
            if (!m_since)
                m_since = now ? now : 1;
            auto before = m_saidAt.find(place);
            if (now - m_since < kSureMs || (before != m_saidAt.end() && now - before->second < kAgainMs))
                return Say::Nothing;
            m_saidAt[place] = now;
            return Say::NotRun;
        }
        // no answers for a while: no NPC is held any more, or we left
        void Quiet(uint32_t now)
        {
            if (m_heard && now - m_heardAt >= kForgetMs)
                *this = AwayNotice{};
        }

    private:
        uint32_t m_since = 0, m_heardAt = 0, m_place = 0;
        std::map<uint32_t, uint32_t> m_saidAt;   // by place
        bool m_heard = false;
    };
}
