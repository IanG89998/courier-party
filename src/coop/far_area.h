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
    inline bool NearGrid(int x, int y, int cx, int cy, int half)
    {
        if (half < 0)
            return false;
        return std::abs(x - cx) <= half + 1 && std::abs(y - cy) <= half + 1;
    }

    using Cell = std::pair<int, int>;

    struct FriendCell
    {
        uint8_t id = 0;
        int x = 0, y = 0;
    };

    struct FarPlan
    {
        std::vector<Cell> attach;
        std::vector<Cell> detach;
        bool memoryFull = false;
    };

    constexpr int kFarAreaRadius = 1;
    constexpr int kFarKeepRadius = 2;
    constexpr int kFarAreaRadiusIndoors = 2;
    constexpr size_t kMaxFarFriends = 3;
    constexpr uint32_t kFarMemoryLimitMb = 3300;

    inline FarPlan PlanFarCells(const std::set<Cell>& ours, std::vector<FriendCell> friends, int cx, int cy, int half,
        uint32_t usedMb)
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
        const int area = half == kNoGrid ? kFarAreaRadiusIndoors : kFarAreaRadius;
        const int keep = half == kNoGrid ? kFarAreaRadiusIndoors + 1 : kFarKeepRadius;
        FarPlan plan;
        for (const Cell& c : ours)
            if (NearGrid(c.first, c.second, cx, cy, half) || !within(c, keep))
                plan.detach.push_back(c);
        for (int ring = 0; ring <= area && plan.attach.empty(); ++ring)
            for (const FriendCell& f : friends)
                for (int dx = -ring; dx <= ring && plan.attach.empty(); ++dx)
                    for (int dy = -ring; dy <= ring && plan.attach.empty(); ++dy)
                    {
                        if (std::abs(dx) != ring && std::abs(dy) != ring)
                            continue;
                        Cell c{f.x + dx, f.y + dy};
                        if (ours.count(c) || NearGrid(c.first, c.second, cx, cy, half))
                            continue;
                        if (usedMb > kFarMemoryLimitMb)
                            plan.memoryFull = true;
                        else
                            plan.attach.push_back(c);
                    }
        return plan;
    }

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
        uint32_t hostCell, uint32_t usedMb, uint32_t now)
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
            if (usedMb > kFarMemoryLimitMb)
                plan.memoryFull = true;
            else
                plan.attach.push_back(c);
            break;
        }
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
}
