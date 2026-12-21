// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/world_items.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace coop
{
    namespace
    {
        float Turn(float a, float b)
        {
            return std::fabs(std::remainder(a - b, 6.2831853f));
        }

        ItemPose PoseOf(const LocalItem& l) { return {l.x, l.y, l.z, l.rx, l.ry, l.rz}; }
        ItemPose PoseOf(const net::ItemState& s) { return {s.x, s.y, s.z, s.rx, s.ry, s.rz}; }
    }

    bool ItemPose::Differs(const ItemPose& o, float distance, float angle) const
    {
        float dx = x - o.x, dy = y - o.y, dz = z - o.z;
        return dx * dx + dy * dy + dz * dz > distance * distance || Turn(rx, o.rx) > angle || Turn(ry, o.ry) > angle ||
            Turn(rz, o.rz) > angle;
    }

    void FriendItems::Heard(const net::ItemState& host, uint32_t now)
    {
        if (m_host.size() >= kMaxKnownItems && m_host.find(host.ref) == m_host.end())
        {
            m_host.clear();
            m_heardAt.clear();
        }
        m_host[host.ref] = host;
        m_heardAt[host.ref] = now;
    }

    void FriendItems::Made(uint32_t hostRef, uint32_t ourRef)
    {
        auto it = m_copies.find(hostRef);
        if (it == m_copies.end())
            return;
        it->second = ourRef;
        if (ourRef)
        {
            // the game reuses the IDs of references it has deleted: what we knew of an item we removed or picked up
            // under this ID isn't this copy's, and would make it look like our own drop
            m_removed.erase(ourRef);
            m_taken.erase(ourRef);
            m_dropped.erase(ourRef);
            m_own.erase(ourRef);
            m_holding.erase(ourRef);
            m_followed.erase(ourRef);
            m_goneHere.erase(ourRef);
            m_switchedOn.erase(ourRef);
            const net::ItemState& host = m_host[hostRef];
            m_seen[ourRef] = {true, host.count, host.base, false, PoseOf(host), false, host.health, host.mods};
        }
    }

    void FriendItems::Taken(uint32_t ourRef, uint32_t hostRef)
    {
        m_taken.insert(ourRef);
        if (hostRef)
            m_copies[hostRef] = 0;
    }

    bool FriendItems::HostKept(uint32_t hostRef) const
    {
        auto taken = m_takenAt.find(hostRef);
        auto heard = m_heardAt.find(hostRef);
        return taken != m_takenAt.end() && heard != m_heardAt.end() &&
            static_cast<int32_t>(heard->second - taken->second) >= static_cast<int32_t>(kTakeSettleMs);
    }

    void FriendItems::Clear()
    {
        m_takenAt.clear();
        m_host.clear();
        m_heardAt.clear();
        m_copies.clear();
        m_seen.clear();
        m_dropped.clear();
        m_removed.clear();
        m_taken.clear();
        m_switchedOn.clear();
        m_goneHere.clear();
        m_parentGaps.clear();
        m_own.clear();
        m_holding.clear();
        m_followed.clear();
        m_inventory.clear();
        m_inventoryBefore.clear();
        m_hasInventory = m_hasInventoryBefore = false;
        m_started = false;
    }

    void FriendItems::Holding(const std::map<uint32_t, int32_t>& counts)
    {
        m_inventory = counts;
        m_hasInventory = true;
    }

    uint32_t FriendItems::OurRefOf(uint32_t hostRef) const
    {
        auto it = m_copies.find(hostRef);
        if (it != m_copies.end())
            return it->second;
        return net::IsMadeWhilePlaying(hostRef) ? 0 : hostRef;
    }

    uint32_t FriendItems::HostRefOf(uint32_t ourRef) const
    {
        if (!ourRef)
            return 0;
        for (const auto& [hostRef, ours] : m_copies)
            if (ours == ourRef)
                return hostRef;
        return net::IsMadeWhilePlaying(ourRef) ? 0 : ourRef;
    }

    ItemActions FriendItems::Look(const std::vector<LocalItem>& local, bool sameArea, uint32_t now)
    {
        ItemActions out;
        struct TakeSeen { uint32_t ourRef; uint32_t copyOf; net::ItemTake take; };
        struct DropSeen { uint32_t ref; net::ItemDrop drop; };
        std::vector<TakeSeen> takes;
        std::vector<DropSeen> drops;
        std::map<uint32_t, uint32_t> hostOf;
        for (const auto& [hostRef, ours] : m_copies)
            if (ours)
                hostOf[ours] = hostRef;

        std::map<uint32_t, Seen> looked;
        for (const LocalItem& l : local)
        {
            if (l.present && (m_removed.erase(l.ref) + m_taken.erase(l.ref)) > 0)
            {
                m_seen.erase(l.ref);
                m_dropped.erase(l.ref);
                m_own.erase(l.ref);
                m_holding.erase(l.ref);
                m_followed.erase(l.ref);
                if (auto c = hostOf.find(l.ref); c != hostOf.end())
                {
                    m_copies[c->second] = 0;
                    hostOf.erase(c);
                }
            }
            auto was = m_seen.find(l.ref);
            bool wasPresent = was == m_seen.end() ? l.present : was->second.present;
            bool afresh = l.present || was == m_seen.end();
            looked[l.ref] = {l.present, afresh ? l.count : was->second.count, l.base, l.nearMe, PoseOf(l), l.movable,
                afresh ? l.health : was->second.health, afresh ? l.mods : was->second.mods};
            bool made = net::IsMadeWhilePlaying(l.ref);
            auto copy = hostOf.find(l.ref);
            uint32_t hostRef = !made ? l.ref : copy != hostOf.end() ? copy->second : 0;

            auto parentWord = l.parent && !made ? m_host.find(hostRef) : m_host.end();
            if (parentWord != m_host.end() && parentWord->second.parent == l.parent &&
                now - m_heardAt[hostRef] <= kHostItemStaleMs)
            {
                uint32_t word = m_heardAt[hostRef];
                if (parentWord->second.parentOn == l.parentOn)
                    m_parentGaps.erase(l.parent);
                else
                {
                    if (m_parentGaps.size() > 256)
                        m_parentGaps.clear();
                    ParentGap& gap = m_parentGaps.emplace(l.parent, ParentGap{word, false}).first->second;
                    if (!gap.asked && word != gap.firstWord)
                    {
                        gap.asked = true;
                        out.parents.push_back({l.parent, parentWord->second.parentOn});
                    }
                }
            }

            if (wasPresent && !l.present && l.nearMe && hostRef && !l.movable && !m_removed.count(l.ref))
            {
                takes.push_back({l.ref, copy != hostOf.end() ? hostRef : 0,
                    {hostRef, l.base, was->second.count, was->second.health, was->second.mods}});
                continue;
            }
            if (!l.present)
            {
                auto host = hostRef ? m_host.find(hostRef) : m_host.end();
                if (host != m_host.end() && host->second.present && m_taken.count(l.ref) && HostKept(hostRef))
                {
                    m_taken.erase(l.ref);
                    m_takenAt.erase(hostRef);
                }
                if (host != m_host.end() && host->second.present && now - m_heardAt[hostRef] <= kHostItemStaleMs &&
                    !m_taken.count(l.ref))
                {
                    uint32_t word = m_heardAt[hostRef];
                    bool settled = m_goneHere.emplace(l.ref, word).first->second != word;
                    bool copied = false;
                    if (settled && !made && !l.deleted && m_switchedOn.insert(l.ref).second)
                        out.enable.push_back(l.ref);
                    else if (settled && !made && l.deleted)
                    {
                        auto copy = m_copies.emplace(hostRef, 0);
                        if (copy.second)
                            out.make.push_back(host->second);
                        copied = copy.first->second != 0;
                    }
                    else if (settled && made && m_copies.count(hostRef))
                    {
                        // our copy went in our game alone (not our player's pick-up): made again below
                        m_copies.erase(hostRef);
                        m_goneHere.erase(l.ref);
                        copied = true;
                    }
                    if (!copied)
                        out.differ.push_back({DesyncKind::Item, hostRef, DesyncAspect::There,
                            "gone here, there in the host's game"});
                }
                else
                    m_goneHere.erase(l.ref);
                continue;
            }
            m_switchedOn.erase(l.ref);
            m_goneHere.erase(l.ref);
            if (made && !hostRef)
            {
                // a kind of item made while playing (the Co-op Teleporter, other mods' own) is ours alone: no other
                // game knows its ID, so it stays here, unsent
                if (net::IsMadeWhilePlaying(l.base))
                    continue;
                if (m_started && l.nearMe && !m_dropped.count(l.ref))
                    drops.push_back({l.ref, {l.base, l.count, l.x, l.y, l.z, l.health, l.mods, m_myPlace}});
                else
                    out.remove.push_back(l.ref);
                continue;
            }
            auto host = m_host.find(hostRef);
            if (host == m_host.end())
                continue;
            const net::ItemState& h = host->second;
            if (!h.present)
            {
                out.remove.push_back(l.ref);
                if (made && !net::IsMadeWhilePlaying(hostRef))
                    m_copies.erase(hostRef);
                out.differ.push_back({DesyncKind::Item, hostRef, DesyncAspect::There, "here, gone in the host's game"});
                continue;
            }
            const ItemPose mine = PoseOf(l);
            uint32_t word = m_heardAt[hostRef];
            if (now - word > kHostItemStaleMs)
            {
                m_own.erase(l.ref);
                m_holding.erase(l.ref);
                continue;
            }

            auto own = m_own.find(l.ref);
            bool fresh = own == m_own.end() && (l.held || (was != m_seen.end() && was->second.present && m_started &&
                sameArea && !l.following && (!l.movable || l.nearMe || was->second.nearMe) &&
                mine.Differs(was->second.pose, kItemMoveDistance, kItemTurnAngle)));
            if (fresh)
            {
                own = m_own.emplace(l.ref, Own{}).first;
                m_followed.erase(l.ref);
            }
            if (own != m_own.end())
            {
                Own& o = own->second;
                bool changed = fresh || mine.Differs(o.sent, kItemNudge, kItemNudgeAngle);
                if (changed || l.held)
                    o.movedAt = now;
                if (changed || l.held != o.held || (l.held && now - o.sentAt >= kHeldResendMs))
                {
                    out.moved.push_back({hostRef, mine.x, mine.y, mine.z, mine.rx, mine.ry, mine.rz, l.held});
                    o.sent = mine;
                    o.held = l.held;
                    o.sentAt = now;
                }
                if (!l.held && now - o.movedAt >= kOwnItemMs)
                    m_own.erase(own);
                m_holding.erase(l.ref);
                continue;
            }

            auto followed = m_followed.find(l.ref);
            bool newWord = followed == m_followed.end() || followed->second != word;
            float dx = l.x - h.x, dy = l.y - h.y, dz = l.z - h.z;
            float off = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!l.following && !l.movable && off > 2 * kItemMoveDistance)
                out.differ.push_back({DesyncKind::Item, hostRef, DesyncAspect::Place,
                    std::to_string(static_cast<int>(off)) + " units from the host's"});
            if (newWord && (h.held || m_holding.count(l.ref) ||
                mine.Differs(PoseOf(h), kItemMoveDistance, kItemTurnAngle)))
            {
                out.move.push_back({l.ref, h.x, h.y, h.z, h.rx, h.ry, h.rz, h.held});
                m_followed[l.ref] = word;
            }
            if (h.held)
                m_holding.insert(l.ref);
            else
                m_holding.erase(l.ref);
        }

        for (auto it = m_host.begin(); it != m_host.end();)
        {
            const net::ItemState& h = it->second;
            if (!net::IsMadeWhilePlaying(h.ref))
            {
                ++it;
                continue;
            }
            auto copy = m_copies.find(h.ref);
            bool elsewhere = m_myPlace && h.space && h.space != m_myPlace;
            if (h.present && copy == m_copies.end() && !elsewhere)
            {
                m_copies[h.ref] = 0;
                out.make.push_back(h);
            }
            else if (h.present && copy != m_copies.end() && !copy->second && !elsewhere && HostKept(h.ref))
            {
                m_takenAt.erase(h.ref);
                out.make.push_back(h);
            }
            else if (!h.present)
            {
                if (copy != m_copies.end())
                {
                    if (copy->second && looked.find(copy->second) == looked.end())
                        out.remove.push_back(copy->second);
                    m_copies.erase(copy);
                }
                m_heardAt.erase(it->first);
                m_takenAt.erase(it->first);
                it = m_host.erase(it);
                continue;
            }
            ++it;
        }
        for (const auto& [ref, seen] : m_seen)
        {
            if (looked.find(ref) != looked.end())
                continue;
            uint32_t hostRef = 0;
            if (!net::IsMadeWhilePlaying(ref))
                hostRef = ref;
            else if (auto copy = hostOf.find(ref); copy != hostOf.end())
                hostRef = copy->second;
            if (sameArea && seen.present && seen.nearMe && hostRef && !seen.movable && !m_removed.count(ref))
                takes.push_back({ref, net::IsMadeWhilePlaying(ref) ? hostRef : 0,
                    {hostRef, seen.base, seen.count, seen.health, seen.mods}});
            else if (hostOf.find(ref) != hostOf.end())
                looked[ref] = seen;
        }

        // Pick-ups and drops: what our player's inventory gained or lost of that kind since the last look. An item
        // that went near us without our player gaining it went in our game alone (an NPC took it, a script); the
        // host's game still has it, and it comes back here. A new item our player didn't drop was made by our game
        // alone (a script); the host's game makes its own.
        std::map<uint32_t, int32_t> takeRoom, dropRoom;
        if (m_hasInventory && m_hasInventoryBefore)
        {
            std::map<uint32_t, int32_t> gained, dropped;
            for (const TakeSeen& t : takes)
                gained[t.take.base] += t.take.count;
            for (const DropSeen& d : drops)
                dropped[d.drop.base] += d.drop.count;
            auto countIn = [](const std::map<uint32_t, int32_t>& m, uint32_t base) {
                auto it = m.find(base);
                return it == m.end() ? 0 : it->second;
            };
            for (uint32_t base : [&] {
                    std::set<uint32_t> kinds;
                    for (const auto& [b, n] : gained)
                        kinds.insert(b);
                    for (const auto& [b, n] : dropped)
                        kinds.insert(b);
                    return kinds;
                }())
            {
                int64_t change = static_cast<int64_t>(countIn(m_inventory, base)) - countIn(m_inventoryBefore, base);
                int64_t took = std::clamp<int64_t>(change + countIn(dropped, base), 0, countIn(gained, base));
                int64_t gave = std::clamp<int64_t>(took - change, 0, countIn(dropped, base));
                takeRoom[base] = static_cast<int32_t>(took);
                dropRoom[base] = static_cast<int32_t>(gave);
            }
        }
        bool judged = m_hasInventory && m_hasInventoryBefore;
        for (const TakeSeen& t : takes)
        {
            int32_t& room = takeRoom[t.take.base];
            if (judged && room < t.take.count)
            {
                out.notTaken.push_back(t.take);
                if (t.copyOf && looked.find(t.ourRef) == looked.end())
                    m_copies.erase(t.copyOf);
                continue;
            }
            room -= t.take.count;
            out.takes.push_back(t.take);
            Taken(t.ourRef, t.copyOf);
            if (m_takenAt.size() > kMaxKnownItems)
                m_takenAt.clear();
            m_takenAt[t.take.ref] = now;
        }
        for (const DropSeen& d : drops)
        {
            int32_t& room = dropRoom[d.drop.base];
            out.remove.push_back(d.ref);
            if (judged && room < d.drop.count)
            {
                out.notDropped.push_back(d.drop);
                continue;
            }
            room -= d.drop.count;
            out.drops.push_back(d.drop);
            m_dropped.insert(d.ref);
        }
        for (auto it = m_dropped.begin(); it != m_dropped.end();)
            it = looked.find(*it) != looked.end() ? std::next(it) : m_dropped.erase(it);
        for (uint32_t ref : out.remove)
            m_removed.insert(ref);
        if (m_taken.size() > kMaxKnownItems)
            m_taken.clear();
        for (auto it = m_removed.begin(); it != m_removed.end();)
            it = looked.find(*it) != looked.end() ||
                std::find(out.remove.begin(), out.remove.end(), *it) != out.remove.end() ? std::next(it) :
                m_removed.erase(it);
        for (auto it = m_own.begin(); it != m_own.end();)
            it = looked.find(it->first) != looked.end() ? std::next(it) : m_own.erase(it);
        for (auto it = m_holding.begin(); it != m_holding.end();)
            it = looked.find(*it) != looked.end() ? std::next(it) : m_holding.erase(it);
        for (auto it = m_goneHere.begin(); it != m_goneHere.end();)
            it = looked.find(it->first) != looked.end() ? std::next(it) : m_goneHere.erase(it);
        for (auto it = m_followed.begin(); it != m_followed.end();)
            it = looked.find(it->first) != looked.end() ? std::next(it) : m_followed.erase(it);
        m_seen = std::move(looked);
        if (m_hasInventory)
        {
            m_inventoryBefore = m_inventory;
            m_hasInventoryBefore = true;
        }
        m_started = true;
        return out;
    }
}
