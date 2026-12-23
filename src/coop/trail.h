// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/floor_check.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace coop
{
    // The way a friend's player came, for their character to walk along. Walking straight at where the player is now
    // cuts corners: at the Novac motel, whose balcony doubles back beside its stairs, the character turned round near
    // the top and walked down again under its player.
    class Trail
    {
    public:
        static constexpr float kStep = 16;        // a point every so many units
        static constexpr size_t kMost = 48;
        static constexpr float kJump = 200;       // further than this in one go is no walk: a new trail
        static constexpr float kLost = 80;        // further than this from the trail: no use following it
        static constexpr float kFollowFrom = 40;  // closer behind than this: straight to the player
        static constexpr size_t kLookOn = 8;      // points searched past the last one reached, so it can't skip a bend
        static constexpr size_t kAimAhead = 2;
        static constexpr float kStairs = 24;      // this much up or down along the trail's end: on stairs
        static constexpr size_t kStairsPoints = 8;
        static constexpr float kMoving = 60;      // units a second
        static constexpr float kTurnMs = 30;

        struct Aim
        {
            float x, y;     // unit vector: which way to walk
            float left;     // how far it still is along the trail
        };

        void Player(float x, float y, float z)
        {
            if (!m_points.empty())
            {
                const Point& last = m_points.back();
                float moved = std::hypot(x - last.x, y - last.y);
                if (moved > kJump || !SameFloor(z, last.z))
                    Clear();
                else if (moved < kStep)
                {
                    m_now = {x, y, z};
                    return;
                }
            }
            m_now = {x, y, z};
            m_points.push_back(m_now);
            if (m_points.size() > kMost)
            {
                m_points.pop_front();
                if (m_at)
                    --m_at;
            }
        }

        // the character is here; false: walk straight at the player
        bool Follow(float x, float y, float z, Aim& aim)
        {
            size_t best = m_points.size();
            float bestOff = kLost;
            for (size_t i = m_at; i < m_points.size() && i <= m_at + kLookOn; ++i)
            {
                float off = std::hypot(m_points[i].x - x, m_points[i].y - y);
                if (off < bestOff && SameFloor(m_points[i].z, z))
                {
                    best = i;
                    bestOff = off;
                }
            }
            if (best == m_points.size())
            {
                // not near where it was on the trail (put back, or pushed away): the newest place it is near
                for (size_t i = m_points.size(); i-- > 0;)
                    if (std::hypot(m_points[i].x - x, m_points[i].y - y) < kStep * 2 && SameFloor(m_points[i].z, z))
                    {
                        best = i;
                        break;
                    }
                if (best == m_points.size())
                    return false;
            }
            m_at = best;
            size_t to = m_at + kAimAhead;
            if (to >= m_points.size())
                return false;
            float dx = m_points[to].x - x, dy = m_points[to].y - y;
            float first = std::hypot(dx, dy), left = first;
            for (size_t i = to; i + 1 < m_points.size(); ++i)
                left += std::hypot(m_points[i + 1].x - m_points[i].x, m_points[i + 1].y - m_points[i].y);
            left += std::hypot(m_now.x - m_points.back().x, m_now.y - m_points.back().y);
            if (left < kFollowFrom || first < 1)
                return false;
            aim = {dx / first, dy / first, left};
            return true;
        }

        // Which way the character faces. On the trail it goes round a bend later than its player, so it is turned by
        // as much as its way differs from theirs; with only their heading its legs would switch direction all the
        // time. aim: null when it isn't following. keep: they stand and aim at something, so face what they face.
        float Heading(float heading, float vx, float vy, const Aim* aim, bool keep, uint32_t now)
        {
            float turn = 0;
            if (aim && std::hypot(vx, vy) > kMoving)
                turn = Wrap(std::atan2(aim->x, aim->y) - std::atan2(vx, vy));
            else if (aim && !keep)
                turn = Wrap(std::atan2(aim->x, aim->y) - heading);
            float dt = static_cast<float>((std::min)(now - m_turnedAt, 100u));
            m_turnedAt = now;
            if (aim)
                m_turning = true;
            if (!m_turning)
                return m_facing = heading;
            m_facing = Wrap(m_facing + Wrap(heading + turn - m_facing) * (1 - std::exp(-dt / kTurnMs)));
            if (!aim && std::fabs(Wrap(heading - m_facing)) < 0.05f)
                m_turning = false;
            return m_facing;
        }

        bool OnStairs() const
        {
            if (m_points.empty())
                return false;
            float low = m_now.z, high = m_now.z;
            for (size_t i = m_points.size(); i-- > 0 && m_points.size() - i <= kStairsPoints;)
            {
                low = (std::min)(low, m_points[i].z);
                high = (std::max)(high, m_points[i].z);
            }
            return high - low > kStairs;
        }

        void Clear()
        {
            m_points.clear();
            m_at = 0;
        }

    private:
        struct Point { float x, y, z; };
        static float Wrap(float a) { return std::remainder(a, 6.2831853f); }
        std::deque<Point> m_points;
        Point m_now{};
        size_t m_at = 0;
        float m_facing = 0;
        bool m_turning = false;   // on its way round a bend, or back to its player's heading after one
        uint32_t m_turnedAt = 0;
    };
}
