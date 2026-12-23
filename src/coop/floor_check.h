// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace coop
{
    // more than a jump or a step, less than one storey of a building (the Novac motel's floors are 246 apart)
    constexpr float kFloorApart = 96;

    inline bool SameFloor(float z, float otherZ) { return std::fabs(z - otherZ) <= kFloorApart; }

    // Whether a friend's character has ended up on another floor than its player. It walks straight at where they
    // are, so at a staircase it can cut the corner and carry on along the floor below, right under them.
    class FloorCheck
    {
    public:
        // on stairs a character a little behind its player is also lower, by up to about as much as it is behind
        static constexpr uint32_t kWrongForMs = 500;    // further off in height than the distance behind explains
        static constexpr uint32_t kAnyForMs = 1500;     // off in height by a floor, however far behind
        static constexpr uint32_t kMaxWaitMs = 8000;    // where it won't stay up (they fly, or no floor here)
        static constexpr uint32_t kGoodForMs = 3000;    // right for this long: the waits start over
        static constexpr uint32_t kGapMs = 500;         // not looked at for this long: nothing before counts

        // behind: how far it is from its player across the ground. True: put it back now.
        bool PutBack(float z, float wantZ, float behind, uint32_t now)
        {
            if (!m_seen || now - m_last > kGapMs)
                *this = FloorCheck();
            m_seen = true;
            m_last = now;
            float apart = std::fabs(z - wantZ);
            bool any = !SameFloor(z, wantZ), wrong = apart > kFloorApart + behind;
            Track(any, m_any, m_anySince, now);
            Track(wrong, m_wrong, m_wrongSince, now);
            if (any)
                m_good = false;
            else if (!m_good)
            {
                m_good = true;
                m_goodSince = now;
            }
            else if (now - m_goodSince >= kGoodForMs)
                m_times = 0;
            uint32_t longer = 1u << m_times;
            if (!(m_wrong && now - m_wrongSince >= (std::min)(kWrongForMs * longer, kMaxWaitMs)) &&
                !(m_any && now - m_anySince >= (std::min)(kAnyForMs * longer, kMaxWaitMs)))
                return false;
            m_any = m_wrong = false;
            if (m_times < 5)
                ++m_times;
            return true;
        }

    private:
        static void Track(bool is, bool& was, uint32_t& since, uint32_t now)
        {
            if (is && !was)
                since = now;
            was = is;
        }

        bool m_seen = false, m_any = false, m_wrong = false, m_good = false;
        uint32_t m_last = 0, m_anySince = 0, m_wrongSince = 0, m_goodSince = 0;
        int m_times = 0;
    };
}
