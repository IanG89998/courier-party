// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/items.h"

#include "coop/clock.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/far_interior.h"
#include "game/second_world.h"
#include "game/havok.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <windows.h>

namespace game
{
    namespace
    {
        uint32_t PlaceOf(const TESObjectREFR* ref)
        {
            const TESObjectCELL* cell = ref ? ref->parentCell : nullptr;
            if (!cell)
                return 0;
            return cell->worldSpace ? cell->worldSpace->refID : cell->refID;
        }

        constexpr uint32_t kLookMs = 500;
        constexpr float kMyReach = 300;
        constexpr float kMyPushReach = 600;
        // what our player can have moved since the last look: something this near while it walks (from the item's
        // middle; movables are larger), this near what it carries, or in front of it when it attacked
        constexpr float kWalkedInto = 130, kWalkedIntoMovable = 260, kPushedByCarried = 100;
        constexpr float kWalked = 8, kShotReach = 2500, kShotAngle = 0.3f;
        constexpr uint32_t kShotMs = 1500;
        constexpr uint32_t kGlideMs = 450;
        constexpr uint32_t kStayMs = 700;
        constexpr uint32_t kHeldStayMs = 10000;
        constexpr uint32_t kSettleMs = 1500;
        constexpr size_t kMaxGlides = 16, kMaxPlaced = 64;
        constexpr uint32_t kFloorsLoadMs = 2000;   // after a loading screen or a door, before floors can be trusted
        constexpr uint32_t kNo3DMs = 10000;
        constexpr float kSank = 8;
        constexpr float kGlideRange = 3000;

        coop::ItemPose PoseOf(const WorldItem& w) { return {w.x, w.y, w.z, w.rx, w.ry, w.rz}; }

        std::string Where(TESObjectREFR* ref)
        {
            WorldItem w = ReadWorldItem(ref);
            char text[96];
            float x, y, z;
            if (Get3DPosition(ref, x, y, z) && (std::fabs(x - w.x) > 4 || std::fabs(y - w.y) > 4 || std::fabs(z - w.z) > 4))
                std::snprintf(text, sizeof(text), "%.0f, %.0f, %.0f (its 3D at %.0f, %.0f, %.0f)", w.x, w.y, w.z, x, y, z);
            else
                std::snprintf(text, sizeof(text), "%.0f, %.0f, %.0f", w.x, w.y, w.z);
            return text;
        }

        void MoveTo(TESObjectREFR* ref, const coop::ItemPose& p) { MoveItem(ref, p.x, p.y, p.z, p.rx, p.ry, p.rz); }

        float AngleBetween(float a, float b, float t)
        {
            return a + std::remainder(b - a, 6.2831853f) * t;
        }

        coop::ItemPose Between(const coop::ItemPose& a, const coop::ItemPose& b, float t)
        {
            return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, AngleBetween(a.rx, b.rx, t),
                AngleBetween(a.ry, b.ry, t), AngleBetween(a.rz, b.rz, t)};
        }
    }

    namespace { bool g_labOldIds = false; }   // tests only: old IDs outlive a load and are deleted unlooked at, as before the fix
#ifdef NVCOOP_LAB
    void LabOldItemIds(bool on) { g_labOldIds = on; }
    bool LabOldItemIds() { return g_labOldIds; }
#endif

    void WorldItems::Update(coop::Coop& coop, uint32_t now)
    {
        if (!coop.InGame())
        {
            m_glides.clear();
            m_settling.clear();
            return;
        }
        TESObjectREFR* us = Player();
        if (const TESObjectCELL* cell = us ? us->parentCell : nullptr)
        {
            const void* place = cell->worldSpace ? static_cast<const void*>(cell->worldSpace) : cell;
            if (place != m_floorArea || InLoadingScreen())
                m_floorsUntil = now + kFloorsLoadMs;
            m_floorArea = place;
        }
        bool host = coop.GetRole() == coop::Role::Host;
        if (host)
            HostApply(coop, now);
        Glides(now);
        if (!host && IsAttackPhase(AnimAction(Player())))
        {
            m_attackedAt = now;
            m_attacked = true;
        }
        if (!coop::IsDue(now, m_nextLook))
            return;
        m_nextLook = now + kLookMs;
        TESObjectREFR* player = Player();
        if (!player || !player->parentCell)
            return;

        LARGE_INTEGER start, end, freq;
        QueryPerformanceCounter(&start);
        uint32_t grabbed = GrabbedItem();
        if (grabbed != m_grabbed)
        {
            if (m_grabbed)
                LOG_DEBUG("Items: our player let go of %08X at %s", m_grabbed, Where(LookupRef(m_grabbed)).c_str());
            if (grabbed)
                LOG_DEBUG("Items: our player carries %08X", grabbed);
        }
        m_grabbed = grabbed;
        std::vector<TESObjectREFR*> refs, movables;
        const float range = LoadedReach();
        ItemsNear(refs, range, host);
        // a dropped Co-op Teleporter: its kind is made while playing, so no other game knows it, and a save would
        // keep it by an ID that means something else on load (Save-load crash); the teleporter gives a new one
        if (TESForm* teleporter = TeleporterItem())
            refs.erase(std::remove_if(refs.begin(), refs.end(), [&](TESObjectREFR* ref) {
                if (!ref->baseForm || ref->baseForm != teleporter)
                    return false;
                if (IsThere(ReadWorldItem(ref)))
                {
                    RemoveWorldItem(ref);
                    LOG_INFO("Items: a dropped Co-op Teleporter (%08X) removed", RefId(ref));
                }
                return true;
            }), refs.end());
        size_t items = refs.size();
        MovablesNear(movables, range, host);
        refs.insert(refs.end(), movables.begin(), movables.end());
        m_near = static_cast<uint32_t>(refs.size());
        if (host)
        {
            std::vector<net::ItemState> states;
            states.reserve(refs.size());
            for (TESObjectREFR* ref : refs)
            {
                WorldItem w = ReadWorldItem(ref);
                TESObjectREFR* parent = TopEnableParent(ref);
                if (parent && net::IsMadeWhilePlaying(RefId(parent)))
                    parent = nullptr;
                // a kind made while playing has another meaning, or none, in a friend's game
                if (w.base && w.count >= 1 && !net::IsMadeWhilePlaying(w.base))
                {
                    Condition c = ItemCondition(ref);
                    states.push_back({RefId(ref), w.base, w.count, IsThere(w), w.x, w.y, w.z, w.rx, w.ry, w.rz,
                        RefId(ref) == m_grabbed, parent ? RefId(parent) : 0, parent && IsEnabled(parent), c.health,
                        c.mods, PlaceOf(ref)});
                }
            }
            coop.SetWorldItems(states);
        }
        else
        {
            std::vector<coop::LocalItem> local;
            local.reserve(refs.size());
            coop::Pose me{};
            const bool posed = GetPose(player, me);
            const float walked = std::sqrt((player->posX - m_lastX) * (player->posX - m_lastX) +
                (player->posY - m_lastY) * (player->posY - m_lastY) + (player->posZ - m_lastZ) * (player->posZ - m_lastZ));
            m_lastX = player->posX;
            m_lastY = player->posY;
            m_lastZ = player->posZ;
            m_attacked = m_attacked && now - m_attackedAt <= kShotMs;
            const WorldItem carried = ReadWorldItem(m_grabbed ? LookupRef(m_grabbed) : nullptr);
            auto byMe = [&](const WorldItem& w, bool movable)
            {
                float x = w.x - player->posX, y = w.y - player->posY, z = w.z - player->posZ;
                float d = std::sqrt(x * x + y * y + z * z);
                if (walked >= kWalked && d < (movable ? kWalkedIntoMovable : kWalkedInto))
                    return true;
                if (m_attacked && posed && d < kShotReach &&
                    std::fabs(std::remainder(std::atan2(x, y) - me.heading, 6.2831853f)) < kShotAngle)
                    return true;
                float cx = w.x - carried.x, cy = w.y - carried.y, cz = w.z - carried.z;
                return m_grabbed && IsThere(carried) &&
                    cx * cx + cy * cy + cz * cz < kPushedByCarried * kPushedByCarried;
            };
            for (size_t i = 0; i < refs.size(); ++i)
            {
                WorldItem w = ReadWorldItem(refs[i]);
                if (!w.base || w.count < 1)
                    continue;
                uint32_t id = RefId(refs[i]);
                bool movable = i >= items;
                float dx = w.x - player->posX, dy = w.y - player->posY, dz = w.z - player->posZ;
                float reach = movable ? kMyPushReach : kMyReach;
                local.push_back({id, w.base, w.count, IsThere(w), w.x, w.y, w.z,
                    dx * dx + dy * dy + dz * dz < reach * reach, w.rx, w.ry, w.rz, id == m_grabbed,
                    Following(id, now), movable, (w.flags & layout::kRefDeleted) != 0});
                Condition c = ItemCondition(refs[i]);
                local.back().health = c.health;
                local.back().mods = c.mods;
                local.back().byMe = byMe(w, movable);
                if (TESObjectREFR* parent = TopEnableParent(refs[i]))
                {
                    local.back().parent = RefId(parent);
                    local.back().parentOn = IsEnabled(parent);
                }
            }
            std::vector<Item> mine;
            if (Contents(player, mine))
            {
                std::map<uint32_t, int32_t> held;
                for (const Item& i : mine)
                    held[i.id] += i.count;
                coop.ItemsHeld(held);
            }
            const void* world = *reinterpret_cast<const void* const*>(
                reinterpret_cast<const char*>(player->parentCell) + layout::kCellWorldSpace);
            const void* area = world ? world : player->parentCell;
            coop::ItemActions actions = coop.LookAtItems(local, area == m_area, PlaceOf(player));
            m_area = area;
            if (actions.letGo)
            {
                LOG_INFO("Items: the host's player carries %08X too; ours let go of it", m_grabbed);
                LetGoOfGrab();
                m_grabbed = 0;
            }
            for (const net::ItemState& h : actions.make)
            {
                TESObjectREFR* made = PlaceItem(h.base, h.count, h.x, h.y, h.z, h.health, h.mods);
                coop.ItemMade(h.ref, made ? RefId(made) : 0);
                if (made)
                    HoldInPlace(made, {h.x, h.y, h.z, h.rx, h.ry, h.rz}, now);
                if (made && !net::IsMadeWhilePlaying(h.ref))
                    LOG_DEBUG("Items: %08X was picked up in our save but is there in the host's game: a copy (%08X) "
                        "in its place", h.ref, RefId(made));
                if (made && (h.health != net::kNoCondition || h.mods))
                {
                    Condition ours = ItemCondition(made);
                    LOG_DEBUG("Items: a copy (%08X) of the host's %08X at its condition, %d%%, mods %d (ours reads "
                        "%d%%, mods %d)", RefId(made), h.ref, h.health, h.mods, ours.health, ours.mods);
                }
                if (made)
                    ++m_made;
                else
                    LOG_WARN("Items: couldn't place a copy of the host's %08X (%d of %08X)", h.ref, h.count, h.base);
            }
#ifdef NVCOOP_LAB
            if (!actions.remove.empty())
            {
                std::string asked;
                for (uint32_t id : actions.remove)
                {
                    const TESObjectREFR* ref = LookupRef(id);
                    char one[48];
                    std::snprintf(one, sizeof(one), ref ? " %08X (%08X)" : " %08X (none)", id,
                        ref && ref->baseForm ? ref->baseForm->refID : 0);
                    asked += one;
                }
                LOG_INFO("Lab: to delete by ID:%s", asked.c_str());
            }
#endif
            for (uint32_t id : actions.remove)
            {
                TESObjectREFR* ref = LookupRef(id);
                auto kind = actions.removeKinds.find(id);
                if (!g_labOldIds && ref && (kind == actions.removeKinds.end() || !ref->baseForm || ref->baseForm->refID != kind->second))
                {
                    LOG_WARN("Items: %08X isn't the item we knew by that ID any more (now of %08X); left alone", id,
                        ref->baseForm ? ref->baseForm->refID : 0);
                    continue;
                }
                RemoveWorldItem(ref);
                ++m_removed;
            }
            for (const coop::ItemActions::Parent& p : actions.parents)
            {
                SetEnabled(LookupRef(p.ref), p.on);
                ++m_made;
                LOG_DEBUG("Items: enable parent %08X switched %s, as in the host's game", p.ref, p.on ? "on" : "off");
            }
            for (uint32_t id : actions.enable)
            {
                SetEnabled(LookupRef(id), true);
                ++m_made;
                LOG_DEBUG("Items: %08X was switched off in our save but is there in the host's game: switched on", id);
            }
            for (const coop::ItemActions::Move& m : actions.move)
            {
                if (m.ref == m_grabbed)
                    continue;
                GlideTo(m.ref, {m.x, m.y, m.z, m.rx, m.ry, m.rz}, m.held, now, "the host");
                ++m_moved;
                ++m_allMoved;
            }
            for (const net::ItemTake& t : actions.notTaken)
                LOG_INFO("Items: %08X (%d of %08X) went near us in our game alone, not to our player; not sent as a "
                    "pick-up (the host's game still has it)", t.ref, t.count, t.base);
            for (const net::ItemDrop& d : actions.notDropped)
                LOG_INFO("Items: %d of %08X appeared near us that our player didn't drop (made by our game alone); "
                    "removed here, not sent (the host's game makes its own)", d.count, d.base);
            m_takes += static_cast<uint32_t>(actions.takes.size());
            m_drops += static_cast<uint32_t>(actions.drops.size());
            m_sent += static_cast<uint32_t>(actions.moved.size());
            m_allSent += static_cast<uint32_t>(actions.moved.size());
        }
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&freq);
        m_lookMs += 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
        ++m_looks;

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && m_looks)
                LOG_INFO("Items: %u near; a look took %.3f ms on average (%u looks); %u pick-ups, %u drops, %u given "
                    "back; %u copies made, %u removed, %u moved here (%s), %u moves of ours sent", m_near,
                    m_lookMs / m_looks, m_looks, m_takes, m_drops, m_refunds, m_made, m_removed, m_moved,
                    host ? "friends' moves" : "the host's places", m_sent);
            m_nextLog = now + 60000;
            m_lookMs = 0;
            m_looks = m_takes = m_drops = m_refunds = m_made = m_removed = m_moved = m_sent = 0;
        }
    }

    void WorldItems::HostApply(coop::Coop& coop, uint32_t now)
    {
        for (const coop::Coop::ItemTakeFrom& t : coop.TakeItemTakes())
        {
            TESObjectREFR* ref = LookupRef(t.take.ref);
            WorldItem w = ReadWorldItem(ref);
            // the same kind as the friend took: an ID the game reused for another item since is not what they took
            if (IsThere(w) && IsItem(w.base) && w.base == t.take.base)
            {
                RemoveWorldItem(ref);
                ++m_takes;
                int32_t here = w.count < 1 ? 1 : w.count;
                if (here != t.take.count)
                {
                    // the friend holds what its game showed; what our item held decides
                    coop.RefundItems(t.playerId, {t.take.base, here - t.take.count, t.take.health, t.take.mods});
                    ++m_refunds;
                    LOG_INFO("Items: %s picked up %08X as %d of %08X; ours held %d, so they were given the difference",
                        coop.NameOf(t.playerId).c_str(), t.take.ref, t.take.count, t.take.base, here);
                }
                else
                    LOG_DEBUG("Items: %s picked up %08X", coop.NameOf(t.playerId).c_str(), t.take.ref);
            }
            else
            {
                coop.RefundItems(t.playerId, {t.take.base, -t.take.count, t.take.health, t.take.mods});
                ++m_refunds;
                LOG_DEBUG("Items: %s picked up %08X, already gone here", coop.NameOf(t.playerId).c_str(), t.take.ref);
            }
        }
        for (const coop::Coop::ItemDropFrom& d : coop.TakeItemDrops())
        {
            const net::ItemDrop& drop = d.drop;
            uint32_t ours = PlaceOf(Player());
            bool there = drop.space && drop.space != ours;
            if (there && !IsFarInterior(drop.space) && !InSecondWorld(drop.space, drop.x, drop.y))
            {
                coop.AnswerDrop(d.playerId, drop.seq, 0);
                ++m_refunds;
                LOG_WARN("Items: %s dropped %d of %08X in place %08X, which our game isn't running; given back",
                    coop.NameOf(d.playerId).c_str(), drop.count, drop.base, drop.space);
                continue;
            }
            TESObjectREFR* placed = PlaceItem(drop.base, drop.count, drop.x, drop.y, drop.z, drop.health, drop.mods);
            if (placed && there)
            {
                MoveIntoPlace(placed, {drop.space, drop.x, drop.y, drop.z, 0});
                LOG_DEBUG("Items: %s's drop (%08X) put in the place we run for them, %08X",
                    coop.NameOf(d.playerId).c_str(), RefId(placed), drop.space);
            }
            if (placed)
            {
                if (!there)
                    HoldInPlace(placed, {drop.x, drop.y, drop.z, drop.rx, drop.ry, drop.rz}, now);
                coop.AnswerDrop(d.playerId, drop.seq, RefId(placed));
                ++m_drops;
                if (drop.health != net::kNoCondition || drop.mods)
                {
                    Condition ours = ItemCondition(placed);
                    LOG_DEBUG("Items: %s dropped %d of %08X at %d%% condition, mods %d (ours, %08X, reads %d%%, "
                        "mods %d)", coop.NameOf(d.playerId).c_str(), drop.count, drop.base, drop.health, drop.mods,
                        RefId(placed), ours.health, ours.mods);
                }
                else
                    LOG_DEBUG("Items: %s dropped %d of %08X", coop.NameOf(d.playerId).c_str(), drop.count, drop.base);
            }
            else
            {
                coop.AnswerDrop(d.playerId, drop.seq, 0);
                ++m_refunds;
                LOG_WARN("Items: couldn't place %s's drop (%d of %08X); given back", coop.NameOf(d.playerId).c_str(),
                    drop.count, drop.base);
            }
        }
        for (const coop::Coop::ItemMoveFrom& f : coop.TakeItemMoves())
        {
            const net::ItemMove& m = f.move;
            if (m.ref == m_grabbed)
                continue;
            GlideTo(m.ref, {m.x, m.y, m.z, m.rx, m.ry, m.rz}, m.held, now, coop.NameOf(f.playerId).c_str());
            ++m_moved;
            ++m_allMoved;
        }
    }

    // A load: the same IDs may be other things after it (as LoAlCo's fork does)
    void WorldItems::Forget()
    {
        m_glides.clear();
        m_settling.clear();
        m_grabbed = 0;
        m_area = nullptr;
    }

    // An item just placed: turned as it lies in the other game, or a corner of it starts inside the floor and it drops
    // through; and kept still until it has its 3D and the floor is there.
    void WorldItems::HoldInPlace(TESObjectREFR* ref, const coop::ItemPose& at, uint32_t now)
    {
        MoveTo(ref, at);
        RestBodies(ref);
        if (m_glides.size() >= kMaxPlaced)
        {
            m_settling[RefId(ref)] = {now, at.z};
            return;
        }
        Glide& g = m_glides[RefId(ref)];
        g.from = g.to = at;
        g.startedAt = now;
        g.held = false;
        g.notBefore = m_floorsUntil;
    }

    void WorldItems::GlideTo(uint32_t id, const coop::ItemPose& to, bool held, uint32_t now, const char* whose)
    {
        TESObjectREFR* ref = LookupRef(id);
        // From LoAlCo's fork (https://github.com/LoAlCo/NewVegasCoop, afe86df): an item already taken or switched off
        // here isn't moved; its physics may be half gone, and moving it is thought to have crashed the game
        WorldItem w = ReadWorldItem(ref);
        if (!ref || !w.inCell || !IsThere(w))
        {
            m_glides.erase(id);
            return;
        }
        bool fresh = m_glides.find(id) == m_glides.end();
        TESObjectREFR* player = Player();
        float dx = player ? to.x - player->posX : 0, dy = player ? to.y - player->posY : 0;
        if (fresh && (!Is3DLoaded(ref) || m_glides.size() >= kMaxGlides || dx * dx + dy * dy > kGlideRange * kGlideRange))
        {
            LOG_DEBUG("Items: %08X put from %s at %s's place (%.0f, %.0f, %.0f) at once: %s", id, Where(ref).c_str(),
                whose, to.x, to.y, to.z, Is3DLoaded(ref) ? "far off" : "not loaded");
            MoveTo(ref, to);
            RestBodies(ref);
            m_settling[id] = {now, to.z};
            return;
        }
        if (fresh)
            LOG_DEBUG("Items: %08X goes from %s to %s's place (%.0f, %.0f, %.0f%s)", id, Where(ref).c_str(), whose,
                to.x, to.y, to.z, held ? ", carried" : "");
        Glide& g = m_glides[id];
        g.from = PoseOf(ReadWorldItem(ref));
        g.to = to;
        g.startedAt = now;
        g.held = held;
        g.notBefore = m_floorsUntil;
    }

    void WorldItems::Glides(uint32_t now)
    {
        uint32_t grabbed = m_glides.empty() ? 0 : GrabbedItem();
        for (auto it = m_glides.begin(); it != m_glides.end();)
        {
            TESObjectREFR* ref = LookupRef(it->first);
            const Glide& g = it->second;
            uint32_t age = now - g.startedAt;
            if (!ref || !IsThere(ReadWorldItem(ref)) || it->first == grabbed ||
                (age > kGlideMs + (g.held ? kHeldStayMs : kStayMs) && coop::IsDue(now, g.notBefore) &&
                    (Is3DLoaded(ref) || age > kNo3DMs)))
            {
                if (ref)
                    LOG_DEBUG("Items: %08X left at %s%s", it->first, Where(ref).c_str(),
                        it->first == grabbed ? " (our player took it)" : "");
                m_settling[it->first] = {now, it->first == grabbed || !ref ? -1e9f : g.to.z};
                it = m_glides.erase(it);
                continue;
            }
            MoveTo(ref, Between(g.from, g.to, age >= kGlideMs ? 1.f : static_cast<float>(age) / kGlideMs));
            RestBodies(ref);
            ++it;
        }
        for (auto it = m_settling.begin(); it != m_settling.end();)
        {
            if (now - it->second.since <= kSettleMs)
            {
                ++it;
                continue;
            }
            WorldItem w = ReadWorldItem(LookupRef(it->first));
            if (IsThere(w) && w.z < it->second.z - kSank && it->first != m_grabbed)
            {
                ++m_sank;
                LOG_INFO("Items: %08X sank %.0f units below where it was put (now at %.0f, %.0f, %.0f)", it->first,
                    it->second.z - w.z, w.x, w.y, w.z);
            }
            it = m_settling.erase(it);
        }
    }

    bool WorldItems::Following(uint32_t ref, uint32_t now) const
    {
        if (m_glides.count(ref))
            return true;
        auto it = m_settling.find(ref);
        return it != m_settling.end() && now - it->second.since <= kSettleMs;
    }
}
