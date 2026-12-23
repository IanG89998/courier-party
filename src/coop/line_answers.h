// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace coop
{
    // A friend's line runs in the host's game. What may be said next can depend on what it did there, so the
    // friend's conversation shows its next options only once the host has answered, or after a while without it.
    class LineAnswers
    {
    public:
        static constexpr uint32_t kMostMs = 2000;

        // a line goes to the host now: the number to send with it
        uint16_t Sent(uint32_t now)
        {
            if (++m_last == 0)
                m_last = 1;
            m_waiting = true;
            m_since = now;
            return m_last;
        }

        // lines are answered in the order they were sent, so only the last one's answer ends the wait
        void Answered(uint16_t seq)
        {
            m_heard = seq;
            if (seq == m_last)
                m_waiting = false;
        }

        // the last line the host is known to be done with, and so everything it took is gone here (0: none)
        uint16_t Heard() const { return m_heard; }

        // <late>: true once, when the wait ends without an answer
        bool Waiting(uint32_t now, bool& late)
        {
            late = m_waiting && now - m_since >= kMostMs;
            if (late)
                m_waiting = false;
            return m_waiting;
        }

        void Forget() { m_waiting = false; }

    private:
        uint16_t m_last = 0, m_heard = 0;
        bool m_waiting = false;
        uint32_t m_since = 0;
    };

    // The host's: what a friend's lines took from it that it may still have been counting when it said the next one
    // (it stopped waiting for the answer). Without this the same items could be sold twice.
    class LineTakings
    {
    public:
        void Took(uint8_t player, uint16_t seq, uint32_t form, int32_t count)
        {
            if (seq && count > 0 && m_taken.size() < 1024)
                m_taken.push_back({player, seq, form, count});
        }

        // the friend's line <seq> comes, and it has heard the answers up to <heard>
        void Said(uint8_t player, uint16_t seq, uint16_t heard)
        {
            auto notAfter = [](uint16_t a, uint16_t b) { return static_cast<int16_t>(a - b) <= 0; };
            m_taken.erase(std::remove_if(m_taken.begin(), m_taken.end(), [&](const Taken& t) {
                // a number not used yet: from before it left and came back
                return t.player == player && ((heard && notAfter(t.seq, heard)) || (seq && notAfter(seq, t.seq)));
            }), m_taken.end());
        }

        int32_t Left(uint8_t player, uint32_t form, int32_t counted) const
        {
            for (const Taken& t : m_taken)
                if (t.player == player && t.form == form)
                    counted -= t.count;
            return (std::max)(0, counted);
        }

        void Clear() { m_taken.clear(); }

    private:
        struct Taken { uint8_t player; uint16_t seq; uint32_t form; int32_t count; };
        std::vector<Taken> m_taken;
    };
}
