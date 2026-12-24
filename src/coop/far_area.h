// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/smoothing.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace coop
{
    constexpr int kNoGrid = -2;
    // In the host's own grid, which the game runs. The cells next to it are run for a friend like any other far cell:
    // left out (until 2026-12-21), a friend three cells from the host stood among frozen NPCs. When the grid moves onto
    // one of ours, FillSlotHook lets go of it first.
    inline int g_gridMargin = 0;   // the lab sets 1: a ring round the grid left out, as before
    inline bool InHostGrid(int x, int y, int cx, int cy, int half)
    {
        return half >= 0 && std::abs(x - cx) <= half + g_gridMargin && std::abs(y - cy) <= half + g_gridMargin;
    }

    using Cell = std::pair<int, int>;

    struct FriendCell
    {
        uint8_t id = 0;
        int x = 0, y = 0;
    };

    // How long friends' areas have been refused for want of memory.
    class RefusedSpell
    {
    public:
        enum class Say { Nothing, Off, OnAgain };
        // OnAgain only once nothing was refused for 3 s: the figure swings around the limit
        Say Look(bool refused, uint32_t now)
        {
            if (refused)
            {
                m_last = now;
                if (m_on)
                    return Say::Nothing;
                m_on = true;
                m_since = now;
                return Say::Off;
            }
            if (!m_on || now - m_last < 3000)
                return Say::Nothing;
            m_on = false;
            return Say::OnAgain;
        }
        uint32_t LastedMs() const { return m_last - m_since; }

    private:
        bool m_on = false;
        uint32_t m_since = 0, m_last = 0;
    };

    struct FarPlan
    {
        std::vector<Cell> attach;
        std::vector<Cell> detach;
        bool memoryFull = false;
    };

    constexpr int kFarAreaRadius = 1;
    constexpr int kFarAreaRadiusWide = 2;   // our player indoors (their own grid isn't running), or plenty of memory
    constexpr size_t kMaxFarFriends = 3;

    // What our game can still allocate. The mod counted "total less free" until 2026-12-22, which takes the space the
    // game's heap has set aside for itself as used: over 1 GB of it with a heap mod
    struct FarMemory
    {
        bool known = false;
        uint32_t looks = 0;        // goes up with each look
        uint32_t freeMb = 0;       // address space nothing has
        uint32_t largestMb = 0;    // its largest single block
        uint32_t reservedMb = 0;   // set aside, not in use: the game's own heap can still take it, textures can't
    };

    enum class Room { None, Some, Plenty };

    constexpr uint32_t kFarLeastFreeMb = 350;      // under it nothing more is attached: one area took 104 MB at most
    constexpr uint32_t kFarTidyFreeMb = 650;       // under it what the game keeps unused goes, before anything is refused
    constexpr uint32_t kFarLeastBlockMb = 128;
    constexpr uint32_t kFarLeastUsableMb = 800;    // free and set aside together
    constexpr uint32_t kFarPlentyFreeMb = 1200;    // over it the block around a friend outdoors is 5x5
    constexpr uint32_t kFarPlentyBlockMb = 512;

    inline Room RoomForMore(const FarMemory& m)
    {
        if (!m.known || m.freeMb < kFarLeastFreeMb || m.largestMb < kFarLeastBlockMb ||
            m.freeMb + m.reservedMb < kFarLeastUsableMb)
            return Room::None;
        return m.freeMb >= kFarPlentyFreeMb && m.largestMb >= kFarPlentyBlockMb ? Room::Plenty : Room::Some;
    }

    inline FarPlan PlanFarCells(const std::set<Cell>& ours, std::vector<FriendCell> friends, int cx, int cy, int half,
        Room room)
    {
        std::sort(friends.begin(), friends.end(), [](const FriendCell& a, const FriendCell& b) { return a.id < b.id; });
        if (friends.size() > kMaxFarFriends)
            friends.resize(kMaxFarFriends);
        auto within = [&](const Cell& c, int r) {
            for (const FriendCell& f : friends)
                if (std::abs(c.first - f.x) <= r && std::abs(c.second - f.y) <= r)
                    return true;
            return false;
        };
        const bool wide = half == kNoGrid || room == Room::Plenty;
        const int area = wide ? kFarAreaRadiusWide : kFarAreaRadius;
        const int keep = area + 1;
        FarPlan plan;
        for (const Cell& c : ours)
            if (InHostGrid(c.first, c.second, cx, cy, half) || !within(c, keep))
                plan.detach.push_back(c);
        for (int ring = 0; ring <= area && plan.attach.empty(); ++ring)
            for (const FriendCell& f : friends)
                for (int dx = -ring; dx <= ring && plan.attach.empty(); ++dx)
                    for (int dy = -ring; dy <= ring && plan.attach.empty(); ++dy)
                    {
                        if (std::abs(dx) != ring && std::abs(dy) != ring)
                            continue;
                        Cell c{f.x + dx, f.y + dy};
                        if (ours.count(c) || InHostGrid(c.first, c.second, cx, cy, half))
                            continue;
                        if (room != Room::None)
                            plan.attach.push_back(c);
                        else if (ring <= kFarAreaRadius)   // the outer ring is extra: going without it is no shortage
                            plan.memoryFull = true;
                    }
        if (plan.memoryFull)   // short of memory for a cell a friend needs: those kept only in case go first
            for (const Cell& c : ours)
                if (!within(c, kFarAreaRadius) && std::find(plan.detach.begin(), plan.detach.end(), c) == plan.detach.end())
                    plan.detach.push_back(c);
        return plan;
    }

    // An outdoor world the host isn't in (Freeside, the Strip), run for a friend who is there: one at a time, and the
    // first to go when memory runs short, before far cells and interiors. It has no limits of its own: it starts with
    // kFarTidyFreeMb free (3x3 cells took 75 to 100 MB on 2026-12-22, so far cells keep room) and goes at Room::None.
    constexpr int kOtherWorld = -3;                   // PlanFarCells: no grid of our player's there
    constexpr uint32_t kOtherWorldKeepMs = 10000;     // with no friend in it, as for an interior
    constexpr uint32_t kOtherWorldRestMs = 60000;     // let go for want of memory: not tried again before this

    struct FriendAway
    {
        uint8_t id = 0;
        uint32_t space = 0;
        int x = 0, y = 0;
    };

    class OtherWorldRule
    {
    public:
        struct Plan
        {
            uint32_t space = 0;      // the world to run, 0 for none
            bool memoryFull = false; // a friend is in one, and it isn't run for want of memory
            const char* why = "";    // when the last one goes
        };

        // friends: those in an outdoor world that may be run, never the host's own (hostWorld)
        Plan Look(std::vector<FriendAway> friends, uint32_t hostWorld, const FarMemory& m, bool othersShort, uint32_t now)
        {
            std::sort(friends.begin(), friends.end(), [](const FriendAway& a, const FriendAway& b) { return a.id < b.id; });
            friends.erase(std::remove_if(friends.begin(), friends.end(), [&](const FriendAway& f) {
                return !f.space || f.space == hostWorld; }), friends.end());
            const bool wanted = std::any_of(friends.begin(), friends.end(), [&](const FriendAway& f) {
                return f.space == m_space; });
            Plan plan;
            if (m_space)
            {
                if (wanted)
                    m_last = now;
                if (m_space == hostWorld)
                    plan.why = "our player is there now";
                else if (othersShort || (m.known && RoomForMore(m) == Room::None))
                {
                    plan.why = "our game is short of memory";
                    m_rest = true;
                    m_restSince = now;
                }
                else if (!wanted && !friends.empty())
                    plan.why = "a friend is in another one";
                else if (!wanted && static_cast<int32_t>(now - m_last) >= static_cast<int32_t>(kOtherWorldKeepMs))
                    plan.why = "no friend in it for 10 s";
                else
                    return plan.space = m_space, plan;
                m_space = 0;
                plan.memoryFull = m_rest && !friends.empty();
                return plan;   // the next one starts on the next look
            }
            if (m_rest && static_cast<int32_t>(now - m_restSince) >= static_cast<int32_t>(kOtherWorldRestMs))
                m_rest = false;
            if (friends.empty())
                return plan;
            if (!m.known)
                return plan;   // memory is looked at once a second
            if (m_rest || othersShort || RoomForMore(m) == Room::None || m.freeMb < kFarTidyFreeMb)
                return plan.memoryFull = true, plan;
            m_last = now;
            return plan.space = m_space = friends.front().space, plan;
        }
        void Forget() { m_space = 0; }

    private:
        uint32_t m_space = 0, m_last = 0, m_restSince = 0;
        bool m_rest = false;
    };

    constexpr size_t kMaxFarInteriors = 3;
    constexpr uint32_t kFarInteriorKeepMs = 10000;

    struct FriendPlace
    {
        uint8_t id = 0;
        uint32_t cell = 0;
    };

    struct InteriorPlan
    {
        std::vector<uint32_t> attach;
        std::vector<uint32_t> detach;
        bool memoryFull = false;
    };

    inline InteriorPlan PlanFarInteriors(std::map<uint32_t, uint32_t>& ours, std::vector<FriendPlace> friends,
        uint32_t hostCell, Room room, uint32_t now, bool cellsRefused = false)
    {
        std::sort(friends.begin(), friends.end(), [](const FriendPlace& a, const FriendPlace& b) { return a.id < b.id; });
        InteriorPlan plan;
        std::vector<uint32_t> wanted;
        for (const FriendPlace& f : friends)
            if (f.cell && f.cell != hostCell && std::find(wanted.begin(), wanted.end(), f.cell) == wanted.end())
                wanted.push_back(f.cell);
        for (uint32_t c : wanted)
            if (auto it = ours.find(c); it != ours.end())
                it->second = now;
        size_t kept = 0;
        for (const auto& [cell, last] : ours)
            if (cell == hostCell || static_cast<int32_t>(now - last) >= static_cast<int32_t>(kFarInteriorKeepMs))
                plan.detach.push_back(cell);
            else
                ++kept;
        for (uint32_t c : wanted)
        {
            if (ours.count(c) || kept >= kMaxFarInteriors)
                continue;
            if (room == Room::None)
                plan.memoryFull = true;
            else
                plan.attach.push_back(c);
            break;
        }
        if (plan.memoryFull || cellsRefused)   // an interior no friend is in is kept 10 s, but not at another's cost
            for (const auto& [cell, last] : ours)
                if (std::find(wanted.begin(), wanted.end(), cell) == wanted.end() &&
                    std::find(plan.detach.begin(), plan.detach.end(), cell) == plan.detach.end())
                    plan.detach.push_back(cell);
        return plan;
    }

    // A far cell's land, as the game's own grid load leaves it (TES::LoadGridCell, GridCellArray::AttachAllLand3D):
    // the vertex data read, the land's 3D built, its collision made and placed in the physics world. A body that
    // goes ragdoll in a cell whose land has no collision yet falls through the ground.
    struct LandState
    {
        bool land = false;       // the cell has a LAND record
        bool data = false;       // its vertex data is read (LoadVertices)
        bool mesh = false;       // its 3D is built (Attach3D)
        bool collision = false;  // its collision is made (CellMopp::QCreated)
        bool placed = false;     // that collision is in the physics world (SetupMopp)
        bool odd = false;        // the land doesn't point back at its cell: not read further, not loaded
    };

    inline bool LandReady(const LandState& s) { return !s.land || (s.data && s.mesh && s.collision && s.placed); }
    inline bool LandWanted(const LandState& s) { return s.land && !s.odd && !LandReady(s); }

    inline std::string LandText(const LandState& s)
    {
        if (!s.land)
            return "no land";
        if (s.odd)
            return "land not as expected (its cell isn't this one)";
        auto yes = [](bool b) { return b ? "yes" : "no"; };
        return std::string(LandReady(s) ? "ready" : "not ready") + " (data " + yes(s.data) + ", 3D " + yes(s.mesh) +
            ", collision " + yes(s.collision) + ", in physics " + yes(s.placed) + ")";
    }

    // when the land of a newly attached far cell is looked at again, in ms after the attach
    constexpr uint32_t kLandLooksMs[] = {1000, 5000};

    inline int LandLookDue(uint32_t attachedAt, int looked, uint32_t now)
    {
        constexpr int n = static_cast<int>(sizeof(kLandLooksMs) / sizeof(kLandLooksMs[0]));
        return looked < n && static_cast<int32_t>(now - attachedAt) >= static_cast<int32_t>(kLandLooksMs[looked]) ?
            looked : -1;
    }

    template <typename T>
    bool TakeOutOfList(T* list, unsigned size, T item)
    {
        if (!list || !item)
            return false;
        for (unsigned i = 0; i < size; ++i)
            if (list[i] == item)
            {
                for (unsigned j = i; j + 1 < size; ++j)
                    list[j] = list[j + 1];
                list[size - 1] = T{};
                return true;
            }
        return false;
    }

    // Before a new item goes into a full list, which pushes the last one out: when the last must stay, the nearest one
    // before it that need not goes to the end instead. False: all must stay
    template <typename T, typename Stays>
    bool FreeTheLastPlace(T* list, unsigned size, Stays stays)
    {
        if (!list || !size || !list[size - 1] || !stays(list[size - 1]))
            return true;
        for (unsigned i = size - 1; i-- > 0;)
            if (!list[i] || !stays(list[i]))
            {
                T out = list[i];
                for (unsigned j = i; j + 1 < size; ++j)
                    list[j] = list[j + 1];
                list[size - 1] = out;
                return true;
            }
        return false;
    }

    // bhkWorld::Update steps until it is at the frame's marker, and the game allows 3 steps a frame. The marker is set
    // before our frame code runs: with the world slowed down after that ("the world waits", speed 0.0001), a step is
    // so small that our second world would need tens of thousands (the host hung after a load, 4 of 4, 2026-12-22).
    inline bool PhysicsStepFits(float marker, float step, float speed)
    {
        float one = step * speed;
        return marker > 0 && one > 0 && marker <= one * 4;
    }

    // In the first frame after the host teleports, the game sets every actor in a far place (a far cell or interior the
    // host runs for a friend) down where the host arrived (wiki: "Far NPCs follow the host").
    // Such a jump: from a far place to next to the host, across more than a cell, in one look.
    constexpr float kOntoPlayer = 1500;
    constexpr float kJumpedAtLeast = 8192;
    inline bool JumpedOntoPlayer(const Pose& before, const Pose& now, bool nowInFarPlace, const Pose& player)
    {
        if (nowInFarPlace || now.space != player.space)
            return false;
        bool besidePlayer = std::hypot(now.x - player.x, now.y - player.y) <= kOntoPlayer;
        bool jumped = before.space != now.space || std::hypot(now.x - before.x, now.y - before.y) >= kJumpedAtLeast;
        return besidePlayer && jumped;
    }

    // Seconds after it was put back, the game can set an actor down again where it did at an earlier arrival, with the
    // host long gone from there (Alexander of the 188 trading post, to the unit where the host arrived two travels
    // before, 2026-12-23; what in the game keeps that spot isn't known).
    constexpr size_t kSetDownKept = 8;
    inline void NoteSetDown(std::vector<Pose>& spots, const Pose& at)
    {
        if (spots.size() >= kSetDownKept)
            spots.erase(spots.begin());
        spots.push_back(at);
    }
    inline bool JumpedOntoOldSpot(const Pose& before, const Pose& now, bool nowInFarPlace, const std::vector<Pose>& spots)
    {
        for (const Pose& spot : spots)
            if (JumpedOntoPlayer(before, now, nowInFarPlace, spot))
                return true;
        return false;
    }

    // An actor the game moves to the host again and again (a Radscorpion every frame for 14 s, 398 times in one lab run,
    // 2026-12-22) stays there after a few tries: each one takes its body out of the physics world and puts it in again.
    struct PutBacks
    {
        int times = 0;
        uint32_t last = 0;
    };
    constexpr int kPutBackMost = 5;
    constexpr uint32_t kPutBackForgetMs = 10000;
    inline bool MayPutBack(PutBacks& p, uint32_t now)
    {
        if (now - p.last >= kPutBackForgetMs)
            p.times = 0;
        p.last = now;
        return ++p.times <= kPutBackMost;
    }
}
