// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/npcs.h"
#include "game/copy_doors.h"
#include "game/far_interior.h"
#include "game/far_cells.h"

#include "coop/copy_kill.h"
#include "coop/held_spot.h"
#include "coop/leftover_copies.h"
#include "coop/copy_revive.h"
#include "coop/levelled_roll.h"
#include "coop/npc_share.h"

#include "coop/clock.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/model_loading.h"
#include "game/standins.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <windows.h>

namespace game
{
    namespace
    {
        constexpr uint32_t kStatsEveryMs = 30000;
        constexpr uint32_t kPuppetStatsEveryMs = 30000;
        float ShowDistance() { return LoadedReach() - 192; }
        constexpr float kShowMargin = 800;
        constexpr uint32_t kBringEveryMs = 1000;
        constexpr uint32_t kBodyRereadMs = 2000;
        constexpr uint32_t kGearEveryMs = 2000;
        constexpr uint32_t kMaxDressings = 3;
        constexpr uint32_t kGunCheckEveryMs = 1000;
        constexpr uint32_t kArmBodyEveryMs = 2500;   // a weapon that falls from the dying is off the body by then
        constexpr int kArmBodyLooks = 12;
        constexpr uint32_t kMakeEveryMs = 250;
        constexpr uint32_t kRemakeEveryMs = 5000;   // a copy that was lost twice in a row
        constexpr uint32_t kSettleMs = 1500;
        constexpr uint32_t kReviveAfterMs = 2000;
        constexpr uint32_t kReviveEveryMs = 3000;
        constexpr uint32_t kWeaponCheckEveryMs = 2000;
        constexpr uint32_t kMaxWeaponGifts = 2;
        constexpr uint32_t kMaxGiftsPerCopy = 10;
        constexpr size_t kMaxTakeBacks = 64;
        constexpr uint32_t kSitCheckEveryMs = 250;
        constexpr uint32_t kHealthCheckEveryMs = 500;
        constexpr uint32_t kHealthOffForMs = 1000;
        constexpr uint32_t kNo3DForMs = 3000;
        constexpr uint32_t kNo3DBringEveryMs = 3000;
        constexpr uint32_t kStandAfterMs = 1000;
        constexpr uint32_t kSwitchOnAfterMs = 3000;
        constexpr uint32_t kSwitchOnHeardMs = 1000;
        constexpr uint32_t kSwitchOnEveryMs = 3000;
        constexpr uint32_t kMaxSwitchOns = 5;
        constexpr uint32_t kHoldLookEveryMs = 250;
        constexpr uint32_t kMissingForMs = 1500;

        double MsSince(const LARGE_INTEGER& start)
        {
            LARGE_INTEGER now, freq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            return 1000.0 * static_cast<double>(now.QuadPart - start.QuadPart) / static_cast<double>(freq.QuadPart);
        }

        float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

        uint32_t RolledAs(TESObjectREFR* actor)
        {
            BaseInfo b = DescribeBase(actor);
            bool actorBase = b.leveledActorType == layout::kFormTypeNpc || b.leveledActorType == layout::kFormTypeCreature;
            return actorBase && !net::IsMadeWhilePlaying(b.leveledActor) ? b.leveledActor : 0;
        }
    }

    void Npcs::Share(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns)
    {
        AnswerSpotAsks(coop);
        if (coop.Remotes().empty())
        {
            m_watched.clear();
            m_bodies.Forget();
            return;
        }
        if (!coop::IsDue(now, m_nextShare))
            return;
        m_nextShare = now + coop::kPoseIntervalMs;
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        for (const net::NpcPile& pile : coop.TakePiles())
        {
            TESObjectREFR* actor = LookupRef(pile.ref);
            Watched& w = m_watched[pile.ref];
            if (!actor || !IsActor(actor) || !IsDead(actor) || w.pile)
                continue;
            MakePile(actor, pile.kind);
            w.pile = pile.kind;
            if (!w.diedAt)
                w.diedAt = now;
            LOG_DEBUG("NPCs: %s (%08X) turned to %s in a friend's game: here too", Name(actor), pile.ref,
                pile.kind == net::kPileGoo ? "goo" : "ash");
        }

        NearbyActors(m_nearby);
        std::vector<coop::Pose> players{myPose};
        for (const auto& [id, remote] : coop.Remotes())
            if (coop::Pose p; remote.motion.Sample(now, p) && (p.space == myPose.space || InRunPlace(p.space, p.x, p.y)))
                players.push_back(p);
        auto nearestPlayer = [&players](const coop::Pose& at) {
            float nearest = 3.0e38f;
            for (const coop::Pose& p : players)
                if (p.space == at.space)
                    nearest = (std::min)(nearest, std::hypot(at.x - p.x, at.y - p.y));
            return nearest;
        };
        std::vector<std::pair<std::pair<bool, float>, std::pair<uint32_t, net::NpcState>>> found;
        std::map<uint32_t, Watched> watched;
        uint32_t notShared = 0, elsewhere = 0;
        LARGE_INTEGER actorStart = start;
        TESObjectREFR *timed = nullptr, *slowest = nullptr;
        double slowestMs = 0;
        auto timeNext = [&](TESObjectREFR* next) {
            if (timed && MsSince(actorStart) > slowestMs)
            {
                slowestMs = MsSince(actorStart);
                slowest = timed;
            }
            QueryPerformanceCounter(&actorStart);
            timed = next;
        };
        for (TESObjectREFR* actor : m_nearby)
        {
            timeNext(actor);
            uint32_t ref = RefId(actor);
            coop::Pose at;
            uint32_t base = 0;
            BaseInfo b = DescribeBase(actor);
            if (net::IsMadeWhilePlaying(ref))
                base = b.leveledBase ? b.leveledBase : b.base;
            else if (b.leveledBase && !net::IsMadeWhilePlaying(b.leveledBase))
                base = b.leveledBase;
            if (actor == Player() || standIns.IsStandIn(actor) || !net::IsSharedRef(ref) || !IsEnabled(actor) || ref == s_labNotHere ||
                (net::IsMadeWhilePlaying(ref) && (!base || net::IsMadeWhilePlaying(base))))
            {
                ++notShared;
                continue;
            }
            if (!GetPose(actor, at) || (at.space != myPose.space && !InRunPlace(at.space, at.x, at.y)))
            {
                ++elsewhere;
                continue;
            }
            bool dead = IsDead(actor), down = !dead && IsKnockedOut(actor);
            m_bodies.Share(coop, actor, ref, at, myPose, now);
            Watched w;
            if (auto it = m_watched.find(ref); it != m_watched.end())
                w = it->second;
            uint8_t flags = net::kNpcDead;
            if (!dead)
            {
                int sitting = 0;
                Stance(actor, flags, sitting);
                if (down)
                    flags |= net::kNpcDown;
                if (sitting)
                    flags |= net::kNpcSitting;
            }
            bool weaponOut = !dead && !down && (flags & coop::Pose::kWeaponOut);
            int shots = -1;
            if (!dead && !down && (weaponOut || coop::IsDue(now, w.nextGunCheck)))
            {
                if (weaponOut && !w.weaponWasOut)
                    w.gun.rounds = -1;
                shots = CountShots(actor, w.gun);
                w.isGun = shots >= 0;
                w.nextGunCheck = now + kGunCheckEveryMs;
            }
            else if (!dead && !down)
                shots = w.isGun ? 0 : -1;
            w.weaponWasOut = weaponOut;
            float maxHealth = MaxHealth(actor);
            net::NpcState n{ref, at.x, at.y, at.z, at.heading, flags, dead ? uint16_t(0) : MovementFlags(actor),
                dead ? 0.0f : Clamp(std::round(Health(actor)), -net::kMaxHealth, net::kMaxHealth),
                maxHealth > 0 ? Clamp(maxHealth, 1, net::kMaxHealth) : 1, dead ? 0 : PlayedIdle(actor),
                dead ? 0 : w.gun.weapon};
            if ((n.idle >> 24) == 0xFF)
                n.idle = 0;
            if ((n.weapon >> 24) == 0xFF)
                n.weapon = 0;
            // always its form: a friend whose game hasn't loaded the cell it comes from makes a copy from it
            n.base = base ? base : (b.base && !net::IsMadeWhilePlaying(b.base) ? b.base : 0);
            n.rolled = RolledAs(actor);
            if (dead)
            {
                if (coop::IsDue(now, w.nextLimbCheck))
                {
                    w.limbs = LimbsGone(actor);
                    w.gun.weapon = HeldWeaponId(actor);   // a body keeps some weapons on and lets others fall
                    w.nextLimbCheck = now + 1000;
                }
                n.limbs = w.limbs;
                n.weapon = (w.gun.weapon >> 24) == 0xFF ? 0 : w.gun.weapon;
                if (!w.diedAt)
                    w.diedAt = now;
                if (!w.pile && now - w.diedAt < 4000)
                    w.pile = PileKind(actor);
                n.pile = w.pile;
                if (coop::IsDue(now, w.nextLootAt))
                {
                    w.nextLootAt = now + kBodyRereadMs + ref % 512;
                    std::vector<Item> items;
                    if (Contents(actor, items))
                    {
                        std::vector<net::ItemCount> list;
                        for (const Item& i : items)
                            list.push_back({i.id, i.count, i.health, i.mods});
                        coop.SetBodyContents(ref, std::move(list));
                    }
                }
            }
            else
                w.diedAt = 0, w.pile = 0, w.nextLootAt = 0;
            w.last = n;
            w.lastSpace = at.space;
            w.leftAt = 0;
            found.push_back({{dead, nearestPlayer(at)}, {at.space, n}});
            if (dead)
            {
                watched[ref] = w;
                continue;
            }
            if (coop::IsDue(now, w.nextGearAt))
            {
                w.nextGearAt = now + kGearEveryMs;
                coop.SetNpcGear(ref, WornGear(actor));
            }

            int action = AnimAction(actor);
            bool started = IsAttackAction(action) && w.action != action;
            bool reloads = IsReloadAction(action) && w.action != action;
            bool released = IsThrowRelease(action) && w.action != action;
            uint32_t gunShots = shots >= 0 ? w.shotCounter.Look(started, IsAttackPhase(action),
                static_cast<uint32_t>(shots), reloads) : 0;
            uint8_t count = shots < 0 ? (started ? 1 : 0) : static_cast<uint8_t>(gunShots < 255 ? gunShots : 255);
            w.action = action;
            watched[ref] = w;
            if (count || reloads || released)
            {
                coop.NpcAttacked(ref, count, reloads, released);
                m_attacks += count;
                m_reloads += reloads ? 1 : 0;
            }
        }
        timeNext(nullptr);
        for (const auto& [ref, w] : m_watched)
        {
            if (watched.count(ref) || !w.lastSpace || (w.last.flags & net::kNpcDead))
                continue;
            uint32_t left = w.leftAt ? w.leftAt : now;
            TESObjectREFR* actor = now - left <= kLeftWordMs ? LookupRef(ref) : nullptr;
            if (!actor || !IsActor(actor) || IsDead(actor) || actor == Player() || standIns.IsStandIn(actor))
                continue;
            Watched& keep = watched[ref] = w;
            keep.leftAt = left;
            if (Is3DLoaded(actor))
                continue;
            net::NpcState n = w.last;
            n.x = actor->posX;
            n.y = actor->posY;
            n.z = actor->posZ;
            n.moves = 0;
            if (!w.leftSaid)
                LOG_DEBUG("NPCs: %s (%08X) left what we run, to %.0f, %.0f: its spot sent to friends for a moment",
                    Name(actor), ref, n.x, n.y);
            keep.leftSaid = true;
            found.push_back({{false, 0.0f}, {w.lastSpace, n}});
        }
        m_watched.swap(watched);
        std::vector<coop::NpcCandidate> candidates;
        for (const auto& f : found)
            candidates.push_back({f.second.first, f.first.first, f.first.second});
        std::vector<net::NpcState> npcs;
        std::vector<uint32_t> spaces;
        for (size_t i : coop::PickNpcs(candidates, coop::kMaxNpcs))
        {
            spaces.push_back(found[i].second.first);
            npcs.push_back(found[i].second.second);
        }
        if (found.size() > coop::kMaxNpcs && coop::IsDue(now, m_nextCapNote))
        {
            m_nextCapNote = now + 30000;
            std::map<uint32_t, std::pair<int, int>> byPlace;
            for (const auto& f : found)
                ++byPlace[f.second.first].first;
            for (uint32_t space : spaces)
                ++byPlace[space].second;
            std::string places;
            for (const auto& [space, n] : byPlace)
            {
                char part[64];
                snprintf(part, sizeof(part), "%s%08X %d of %d", places.empty() ? "" : ", ", space, n.second, n.first);
                places += part;
            }
            LOG_INFO("NPCs: %zu near the group, more than the %zu shared at once; each place gets its share (%s)",
                found.size(), coop::kMaxNpcs, places.c_str());
        }
        if (found.empty() != m_foundNone)
        {
            m_foundNone = found.empty();
            LOG_INFO("NPCs: %s near us (%zu actors: %u players, switched off or ones a friend can't make, %u in "
                "another place; we're in %08X)", m_foundNone ? "no one to share" : "sharing again", m_nearby.size(),
                notShared, elsewhere, myPose.space);
        }
        coop.SetNpcs(myPose.space, std::move(npcs), std::move(spaces));

        double ms = MsSince(start);
        if (ms > 20 && slowest)
            LOG_INFO("NPCs: a look took %.1f ms; the slowest was %08X (%s), %.1f ms", ms, RefId(slowest), Name(slowest),
                slowestMs);
        m_shareMs += ms;
        ++m_shares;
        LogStats(now, found.size());
    }

    void Npcs::CheckDesyncs(coop::Coop& coop, uint32_t now, const coop::Pose& myPose)
    {
        if (coop.GetRole() != coop::Role::Friend || !coop.InGame() || !coop::IsDue(now, m_nextDesyncCheck))
            return;
        m_nextDesyncCheck = now + 1000;
        if (coop::IsDue(now, m_nextDesyncLog))
        {
            if (m_nextDesyncLog)
                LOG_DEBUG("Desync checks: %u looks at NPCs, %u disagreeing (the last 30 s)", m_desyncLooks, m_desyncSeen);
            m_nextDesyncLog = now + 30000;
            m_desyncLooks = m_desyncSeen = 0;
        }
        auto saw = [&](coop::Disagreement d) {
            ++m_desyncSeen;
            TESObjectREFR* ours = Find(d.ref);
            if (!ours)
                ours = LookupRef(d.ref);
            coop::Pose at;
            if (auto shared = coop.Npcs().find(d.ref); shared != coop.Npcs().end() && shared->second.motion.Sample(now, at))
            {
                char text[160];
                auto why = m_notHere.find(d.ref);
                snprintf(text, sizeof(text), " (%s, %.0f away%s%s)", ours ? Name(ours) : "no name: not in our game",
                    std::hypot(at.x - myPose.x, at.y - myPose.y), !ours && !net::IsMadeWhilePlaying(d.ref) ?
                    ", its home cell isn't loaded" : "", why != m_notHere.end() ? (std::string("; ") + why->second).c_str() : "");
                d.about = text;
            }
            else if (ours && GetPose(ours, at))
                d.about = std::string(" (") + Name(ours) + ", " +
                    std::to_string(static_cast<int>(std::hypot(at.x - myPose.x, at.y - myPose.y))) + " away)";
            coop.SawDesync(d);
        };
        const float checkDistance = ShowDistance() - 1000;
        constexpr float kPlaceOff = 400;
        constexpr float kFloorOff = 300;   // more than a storey
        for (const auto& [ref, npc] : coop.Npcs())
        {
            coop::Pose host;
            if (now - npc.heardAt > 2000 || !npc.motion.Sample(now, host) || host.space != myPose.space ||
                std::hypot(host.x - myPose.x, host.y - myPose.y) > checkDistance)
                continue;
            ++m_desyncLooks;
            TESObjectREFR* ours = Find(ref);
            if (!ours)
            {
                if (!npc.dead)
                    saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::There, "not here"});
                continue;
            }
            if (!IsEnabled(ours))
            {
                saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::There, "switched off here"});
                continue;
            }
            bool dead = IsDead(ours);
            if (dead != npc.dead)
            {
                saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::Life,
                    dead ? "dead here, alive in the host's game" : "alive here, dead in the host's game"});
                continue;
            }
            if (dead)
                continue;
            coop::Pose at;
            if (GetPose(ours, at))
            {
                float off = std::hypot(at.x - host.x, at.y - host.y);
                if (off > kPlaceOff)
                    saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::Place,
                        std::to_string(static_cast<int>(off)) + " units from the host's"});
                else if (float up = at.z - host.z; std::fabs(up) > kFloorOff)
                    saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::Height, std::to_string(static_cast<int>(std::fabs(up))) +
                        (up > 0 ? " units above the host's" : " units below the host's")});
            }
            if (uint8_t leader; coop.CompanionLeader(ref, leader) && npc.gearChanges && !InventoryBusy(ours))
            {
                std::vector<net::WornItem> worn = WornGear(ours);
                size_t missing = std::count_if(npc.gear.begin(), npc.gear.end(), [&](const net::WornItem& g) {
                    return std::find(worn.begin(), worn.end(), g) == worn.end(); });
                size_t extra = std::count_if(worn.begin(), worn.end(), [&](const net::WornItem& g) {
                    return std::find(npc.gear.begin(), npc.gear.end(), g) == npc.gear.end(); });
                if (missing + extra)
                    saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::Gear, "wears " + std::to_string(extra) +
                        " things it shouldn't and lacks " + std::to_string(missing)});
            }
            float health = Health(ours);
            float allowed = npc.maxHealth * 0.25f > 10 ? npc.maxHealth * 0.25f : 10;
            if (npc.maxHealth > 0 && std::fabs(health - npc.health) > allowed)
                saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::Health, "health " +
                    std::to_string(static_cast<int>(health)) + " here, " + std::to_string(static_cast<int>(npc.health)) +
                    " in the host's game"});
        }
        // and the other way round: one that lives here and isn't there in the host's game, though that runs the place.
        // Held still or not, only we see it (marks 4 and 6 of 2026-12-23 gave no warning)
        coop::Pose hostAt;
        auto host = coop.Remotes().find(coop::kHostPlayerId);
        bool hostKnown = host != coop.Remotes().end() && host->second.motion.Newest(hostAt);
        for (const auto& [ref, h] : m_heldActors)
        {
            TESObjectREFR* actor = LookupRef(ref);
            coop::Pose at;
            if (!actor || !IsActor(actor) || !IsEnabled(actor) || IsDead(actor) || !GetPose(actor, at) ||
                at.space != myPose.space || std::hypot(at.x - myPose.x, at.y - myPose.y) > checkDistance)
                continue;
            ++m_desyncLooks;
            // one made while playing here has a number of our own, so the host can't be asked about it
            bool hostWouldSee = net::IsMadeWhilePlaying(ref) ? hostKnown && hostAt.space == at.space &&
                std::hypot(at.x - hostAt.x, at.y - hostAt.y) <= checkDistance : h.hereRun;
            if (hostWouldSee)
                saw({coop::DesyncKind::Npc, ref, coop::DesyncAspect::There, "here only; in the host's game it is " +
                    (h.answer.empty() ? std::string("not known") : h.answer)});
        }
    }

    void Npcs::Update(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns)
    {
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        UpdateCopies(coop, now, myPose, standIns);
        HoldUnshared(coop, now, myPose, standIns);
#ifdef NVCOOP_LAB
        // Again and again, as an AI on its way does: the first use only starts to fade it out, one during that lets it go
        for (auto& [_, m] : m_made)
            if (TESObjectREFR* copy = s_labDoor && m.usedDoor < 200 ? LookupRef(m.localId) : nullptr; IsSharedCopy(copy))
            {
                ++m.usedDoor;
                game::LabUseDoor(s_labDoor, copy);
            }
#endif
        m_updateMs += MsSince(start);
        ++m_updates;
        LogStats(now, coop.Npcs().size());
    }

    namespace
    {
        uint32_t PlaceAnywhere(const TESObjectREFR* ref)
        {
            const TESObjectCELL* cell = ref ? ref->parentCell : nullptr;
            if (!cell && ref)
            {
                const void* extra = ExtraOf(ref, kExtraData_PersistentCell);
                cell = extra ? *reinterpret_cast<const TESObjectCELL* const*>(static_cast<const char*>(extra) + 0xC)
                    : nullptr;
            }
            if (!cell)
                return 0;
            return cell->worldSpace ? cell->worldSpace->refID : cell->refID;
        }

        // our game runs that place: our own interior or grid, or a far place kept for a friend
        bool RunsPlace(uint32_t space, float x, float y)
        {
            coop::Pose me;
            if (GetPose(Player(), me) && me.space == space && (IsInteriorPlace(space) ||
                IsGridCell(static_cast<int>(std::floor(x / 4096.0f)), static_cast<int>(std::floor(y / 4096.0f)))))
                return true;
            return InRunPlace(space, x, y);
        }
    }

    void Npcs::AnswerSpotAsks(coop::Coop& coop)
    {
        for (const coop::Coop::SpotAskFrom& a : coop.TakeNpcSpotAsks())
        {
            std::vector<net::NpcSpot> spots;
            for (const net::HeldNpc& held : a.ask.held)
            {
                uint32_t ref = held.ref;
                net::NpcSpot s;
                s.ref = ref;
                TESObjectREFR* actor = ref == s_labNotHere ? nullptr : LookupRef(ref);
                if (actor && IsActor(actor) && actor != Player())
                {
                    s.state = net::kSpotExists;
                    if (!IsEnabled(actor) || (actor->flags & layout::kRefDeleted))
                        s.state |= net::kSpotOff;
                    if (IsDead(actor))
                        s.state |= net::kSpotDead;
                    if (Is3DLoaded(actor))
                        s.state |= net::kSpotLoaded;
                    if ((s.space = PlaceAnywhere(actor)) != 0)
                    {
                        s.known = true;
                        s.x = actor->posX;
                        s.y = actor->posY;
                        s.z = actor->posZ;
                        if (RunsPlace(s.space, s.x, s.y))
                            s.state |= net::kSpotRun;
                    }
                }
                if (RunsPlace(held.space, held.x, held.y) && (IsInteriorPlace(held.space) ||
                    IsOutdoorCellLoaded(held.space, held.x, held.y)))
                    s.state |= net::kSpotHereRun;
                // each answer once per NPC: what a friend's log says it holds, and why our game doesn't share it
                std::string text = coop::SpotText(s);
                if (std::string& said = m_spotSaid[ref]; said != text)
                {
                    said = text;
                    coop::Pose p{};
                    auto who = coop.Remotes().find(a.playerId);
                    bool known = who != coop.Remotes().end() && who->second.motion.Newest(p);
                    LOG_INFO("NPCs: a friend holds %08X still: here it is %s; the friend is at %.0f, %.0f in %08X (cell "
                        "%d, %d), which we %s", ref, text.c_str(), p.x, p.y, p.space,
                        static_cast<int>(std::floor(p.x / 4096.0f)), static_cast<int>(std::floor(p.y / 4096.0f)),
                        !known ? "don't know" : RunsPlace(p.space, p.x, p.y) ? "run" : "don't run");
                }
                spots.push_back(s);
            }
            coop::Pose p{};
            auto who = coop.Remotes().find(a.playerId);
            bool known = who != coop.Remotes().end() && who->second.motion.Newest(p);
            coop.AnswerNpcSpots(a.playerId, spots, !known || RunsPlace(p.space, p.x, p.y));
        }
    }

    void Npcs::AskWhereHeldAre(coop::Coop& coop, uint32_t now, const coop::Pose& myPose)
    {
        for (const net::NpcSpot& s : coop.TakeNpcSpots())
        {
            if (m_hidden.count(s.ref))
            {
                if ((s.state & net::kSpotExists) && !coop::GoneForHost(s) &&
                    (!s.known || LoadedPlace({s.space, s.x, s.y, s.z, 0}, myPose)))
                    ShowAgain(s.ref, ("the host's game has it " + coop::SpotText(s)).c_str());
                continue;
            }
            auto h = m_heldActors.find(s.ref);
            TESObjectREFR* actor = h != m_heldActors.end() ? LookupRef(s.ref) : nullptr;
            if (!actor || !IsActor(actor))
                continue;
            if (std::string text = coop::SpotText(s); text != h->second.answer)
            {
                h->second.answer = text;
                LOG_INFO("NPCs: %s (%08X), held %.0f units from us: the host's game has it %s%s", Name(actor), s.ref,
                    std::hypot(actor->posX - myPose.x, actor->posY - myPose.y), text.c_str(), s.known ?
                    (" at " + std::to_string(static_cast<int>(s.x)) + ", " + std::to_string(static_cast<int>(s.y))).c_str() : "");
            }
            h->second.hereRun = (s.state & net::kSpotHereRun) != 0;
            if (coop::GoneForHost(s) && !s_labOld && !s_labKeepOnlyHere)
            {
                LOG_INFO("NPCs: %s (%08X), held, isn't there for the host: switched off here too", Name(actor), s.ref);
                m_hidden.insert(s.ref);
                SwitchOffOriginal(actor);
                m_nextHoldLook = 0;   // the hold itself ends at the next look: it isn't switched on any more
                continue;
            }
            if (!s.known)
                continue;
            coop::Pose there{s.space, s.x, s.y, s.z, 0};
            if (LoadedPlace(there, myPose))
                continue;
            if (!s_labOld)
            {
                HideAway(s.ref, actor, there);
                m_nextHoldLook = 0;
                continue;
            }
            h->second.spot = there;
            bool moved = s.space == myPose.space ? (Move(actor, there), true) : MoveIntoPlace(actor, there);
            LOG_INFO("NPCs: %s (%08X): the host's game has it out of our view (%.0f, %.0f in %08X)%s", Name(actor),
                s.ref, s.x, s.y, s.space, moved ? ": ours goes there too" : "; not a place here: held");
        }
        std::vector<net::HeldNpc> ask;
        std::vector<uint32_t> all;
        for (uint32_t ref : m_hidden)
            if (InLoadedPlace(LookupRef(ref), myPose))
                all.push_back(ref);
        for (const auto& [ref, h] : m_heldActors)
            all.push_back(ref);
        for (uint32_t ref : all)
        {
            auto asked = m_spotAskedAt.find(ref);
            if (net::IsMadeWhilePlaying(ref) || (asked != m_spotAskedAt.end() && now - asked->second < kSpotAskEveryMs))
                continue;
            if (ask.size() < net::kMaxNpcSpotAsks)
            {
                coop::Pose at{};
                GetPose(LookupRef(ref), at);
                ask.push_back({ref, at.space, at.x, at.y});
                m_spotAskedAt[ref] = now;
            }
        }
        for (auto it = m_spotAskedAt.begin(); it != m_spotAskedAt.end();)
            it = m_heldActors.count(it->first) || m_hidden.count(it->first) ? std::next(it) : m_spotAskedAt.erase(it);
        coop.AskNpcSpots(ask);
    }

    void Npcs::HoldUnshared(coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns)
    {
        if (coop.GetRole() != coop::Role::Friend || !coop.InGame())
        {
            if (m_holds.Count() || !m_hidden.empty())
                ReleaseHolds();
            return;
        }
        if (coop::IsDue(now, m_nextHoldLook))
        {
            m_nextHoldLook = now + kHoldLookEveryMs;
            ShowHidden(coop, myPose);
            NearbyActors(m_nearby);
            std::vector<coop::LocalActor> nearby;
            nearby.reserve(m_nearby.size());
            std::vector<TESObjectREFR*> leftovers;
            for (TESObjectREFR* actor : m_nearby)
            {
                if (IsLeftover(actor, coop, standIns))
                {
                    leftovers.push_back(actor);
                    continue;
                }
                coop::LocalActor a;
                a.ref = RefId(actor);
                a.playerOrStandIn = actor == Player() || standIns.IsStandIn(actor);
                coop::HostSide side = HostSideOf(a.ref, coop);
                a.ourCopy = side.ourCopy;
                a.sharedByHost = side.shared;
                a.enabled = IsEnabled(actor);
                a.alive = !IsDead(actor);
                a.loaded = Is3DLoaded(actor);
                coop::Pose at;
                a.samePlace = GetPose(actor, at) && at.space == myPose.space;
                nearby.push_back(a);
            }
            if (!leftovers.empty())
                SwitchOffLeftovers(leftovers);
            coop::Holds::Changes changes = m_holds.Look(nearby, coop.Npcs().size() >= coop::kMaxNpcs);
            for (const coop::Holds::Released& r : changes.release)
            {
                coop::HostSide side = HostSideOf(r.ref, coop);
                LetGoOfHold(r, side.ourCopy || side.shared);
            }
            for (auto it = m_lastHostSpot.begin(); it != m_lastHostSpot.end();)
                it = now - it->second.at > kHostSpotMs ? m_lastHostSpot.erase(it) : std::next(it);
            for (uint32_t ref : changes.start)
            {
                TESObjectREFR* actor = LookupRef(ref);
                coop::Pose spot;
                if (!actor || !GetPose(actor, spot))
                    continue;
                if (auto last = m_lastHostSpot.find(ref); last != m_lastHostSpot.end() &&
                    last->second.pose.space == myPose.space && !LoadedPlace(last->second.pose, myPose))
                {
                    if (s_labOld)
                        Move(actor, last->second.pose);
                    else
                        HideAway(ref, actor, last->second.pose);
                    m_lastHostSpot.erase(last);
                    continue;
                }
                spot.flags = 0;
                spot.moves = 0;
                Held& h = m_heldActors[ref];
                h.spot = spot;
                char who[96];
                snprintf(who, sizeof(who), "%s (%08X, held)", Name(actor), ref);
                h.puppet.Start(who, kPuppetStatsEveryMs, false, true);
                SetCombatOff(actor, true);
                m_holds.NoteGhost(ref, IsGhost(actor));
                SetGhost(actor, true);
                ++m_holdsStarted;
                LOG_INFO("NPCs: %s (%08X) is near us but the host's game doesn't share it (not running it there); "
                    "held still", Name(actor), ref);
            }
            AskWhereHeldAre(coop, now, myPose);
        }
        for (auto& [ref, h] : m_heldActors)
        {
            TESObjectREFR* actor = LookupRef(ref);
            coop::Pose at;
            if (coop::HostSide side = HostSideOf(ref, coop); side.ourCopy || side.shared)
                continue;
            if (actor && IsActor(actor) && Is3DLoaded(actor) && GetPose(actor, at) && at.space == h.spot.space)
                h.puppet.Update(actor, h.spot, now);
        }
    }

    coop::HostSide Npcs::HostSideOf(uint32_t localRef, const coop::Coop& coop) const
    {
        return coop::WhoRuns(localRef, coop.Npcs().count(localRef) != 0, m_entries.count(localRef) != 0,
            net::IsMadeWhilePlaying(localRef) && HostRefOf(localRef) != 0);
    }

    void Npcs::LetGoOfHold(const coop::Holds::Released& held, bool nowOurCopy)
    {
        uint32_t ref = held.ref;
        auto it = m_heldActors.find(ref);
        if (it == m_heldActors.end())
            return;
        TESObjectREFR* actor = LookupRef(ref);
        if (actor && !IsActor(actor))
            actor = nullptr;
        if (actor)
            SetGhost(actor, held.wasGhost);
        if (nowOurCopy)
            LOG_INFO("NPCs: %08X, held, is shared by the host now", ref);
        else if (actor)
        {
            it->second.puppet.Release(actor);
            SetCombatOff(actor, false);
            LOG_DEBUG("NPCs: %08X, held, is let go (gone from near us)", ref);
        }
        m_heldActors.erase(it);
    }

    std::vector<Npcs::HeldRow> Npcs::HeldNow() const
    {
        std::vector<HeldRow> rows;
        for (const auto& [ref, h] : m_heldActors)
            rows.push_back({ref, false, h.answer});
        for (uint32_t ref : m_hidden)
            rows.push_back({ref, true, "off, dead or out of view"});
        return rows;
    }

    bool Npcs::LoadedPlace(const coop::Pose& at, const coop::Pose& myPose)
    {
        return at.space == myPose.space && (IsInteriorPlace(myPose.space) ||
            IsGridCell(static_cast<int>(std::floor(at.x / 4096.0f)), static_cast<int>(std::floor(at.y / 4096.0f))));
    }

    // Whether one of ours that we switched off can be switched on. Not while its place isn't loaded, or is just being
    // unloaded because we travelled away: the game then runs its AI there and crashes about 4 s later (+F154A and
    // +4AD3B7, 2026-12-22: the dumps show our own NCR Trooper 000E35D2 being run, switched on when we left).
    bool Npcs::InLoadedPlace(TESObjectREFR* ours, const coop::Pose& myPose)
    {
        coop::Pose at;
        return ours && IsActor(ours) && GetPose(ours, at) && LoadedPlace(at, myPose);
    }

    // The host has it where our game has nothing loaded. Ours isn't moved there: the game unloads an NPC moved into a
    // cell that isn't loaded, and BunPirate saw a friend's game crash a second later (cde8238). It is
    // switched off where it is until the host has it in view again.
    void Npcs::HideAway(uint32_t ref, TESObjectREFR* actor, const coop::Pose& there)
    {
        LOG_INFO("NPCs: %s (%08X) is out of our view in the host's game (%.0f, %.0f in %08X): switched off here until "
            "it is back", Name(actor), ref, there.x, there.y, there.space);
        m_hidden.insert(ref);
        SwitchOffOriginal(actor);
    }

    void Npcs::ShowAgain(uint32_t ref, const char* why)
    {
        m_hidden.erase(ref);
        TESObjectREFR* actor = LookupRef(ref);
        if (!actor || !IsActor(actor))
            return;
        PutBackOriginal(ref);
        LOG_INFO("NPCs: %s (%08X) switched on here again: %s", Name(actor), ref, why);
    }

    void Npcs::ShowHidden(coop::Coop& coop, const coop::Pose& myPose)
    {
        for (uint32_t ref : std::vector<uint32_t>(m_hidden.begin(), m_hidden.end()))
        {
            TESObjectREFR* ours = LookupRef(ref);
            auto shared = coop.Npcs().find(ref);
            coop::Pose newest;
            bool placed = shared != coop.Npcs().end() && shared->second.motion.Newest(newest);
            if (InLoadedPlace(ours, myPose))
            {
                if (shared != coop.Npcs().end() && (!placed || LoadedPlace(newest, myPose)))
                    ShowAgain(ref, "the host shares it now");
                continue;
            }
            // Left behind: it stays off there until we are back. But when the host's has come to where we are now, as a
            // companion does who travels with the host while we follow, ours comes too: moved while it is still off, and
            // switched on at a later look, once it stands in a place that is loaded.
            if (s_labLeaveHidden || !ours || !IsActor(ours) || !placed || !LoadedPlace(newest, myPose))
                continue;
            LOG_INFO("NPCs: %s (%08X), switched off where we left it, is near us in the host's game now: ours comes here",
                Name(ours), ref);
            BringToPlayer(ours);
            Move(ours, newest);
        }
    }

    void Npcs::ReleaseHolds()
    {
        for (uint32_t ref : std::vector<uint32_t>(m_hidden.begin(), m_hidden.end()))
            ShowAgain(ref, "no longer in a co-op game");
        for (const coop::Holds::Released& held : m_holds.ReleaseAll())
            LetGoOfHold(held, false);
        m_heldActors.clear();
    }

    void Npcs::UpdateCopies(const coop::Coop& coop, uint32_t now, const coop::Pose& myPose, const StandIns& standIns)
    {
        const auto& shared = coop.Npcs();
        std::vector<std::pair<uint32_t, bool>> hostRuns;
        for (const auto& [ref, npc] : shared)
            if (TESObjectREFR* ours = Find(ref))
                hostRuns.emplace_back(RefId(ours), npc.dead);
        SetHostNpcs(true, hostRuns);
        TakeBackWhenClosed();

        for (auto it = m_made.begin(); it != m_made.end();)
        {
            uint32_t ref = it->first;
            ++it;
            if (!shared.count(ref) && !InventoryBusy(Find(ref)))
                Unmake(ref);
        }
        ParkLost();
        for (auto it = m_remakeAt.begin(); it != m_remakeAt.end();)
            it = shared.count(it->first) ? std::next(it) : m_remakeAt.erase(it);
        // a host on a loading screen shares nothing, and often shares the same ones again after it
        auto host = coop.Remotes().find(coop::kHostPlayerId);
        bool hostSilent = host == coop.Remotes().end() ||
            static_cast<int32_t>(now - host->second.movedAt) > static_cast<int32_t>(kHostSilentMs);
        for (auto it = m_rerolled.begin(); it != m_rerolled.end();)
        {
            TESObjectREFR* own = LookupRef(it->first);
            uint32_t& freeSince = it->second;
            if (hostSilent || shared.count(it->first) || m_made.count(it->first) || !InLoadedPlace(own, myPose))
                freeSince = 0;   // still off when we come back: a copy stands for it again, or it is switched on then
            else if (!freeSince)
                freeSince = now ? now : 1;
            if (!freeSince || now - freeSince < kRerolledOnMs)
            {
                ++it;
                continue;
            }
            LOG_INFO("NPCs: %s (%08X) is switched on again: no copy stands for it any more", Name(own), it->first);
            PutBackOriginal(it->first);
            it = m_rerolled.erase(it);
        }
        KeepOriginalsOff(now);
        auto stillHere = [&](uint32_t ref) {
            TESObjectREFR* a = Find(ref);
            coop::Pose at;
            return a && IsActor(a) && Is3DLoaded(a) && GetPose(a, at) && at.space == myPose.space;
        };
        for (auto it = m_entries.begin(); it != m_entries.end();)
        {
            uint32_t ref = it->first;
            ++it;
            if (!shared.count(ref))
            {
                Release(ref);
                m_nextHoldLook = 0;
            }
        }
        for (auto it = m_killed.begin(); it != m_killed.end();)
            it = shared.count(it->first) ? std::next(it) : m_killed.erase(it);
        for (auto it = m_armedBodies.begin(); it != m_armedBodies.end();)
            it = shared.count(it->first) ? std::next(it) : m_armedBodies.erase(it);
        for (auto it = m_nextRevive.begin(); it != m_nextRevive.end();)
            it = shared.count(it->first) ? std::next(it) : m_nextRevive.erase(it);
        for (auto it = m_revives.begin(); it != m_revives.end();)
            it = shared.count(it->first) ? std::next(it) : m_revives.erase(it);
        for (auto it = m_switchedOff.begin(); it != m_switchedOff.end();)
            it = shared.count(it->first) ? std::next(it) : m_switchedOff.erase(it);
        for (auto it = m_missing.begin(); it != m_missing.end();)
            it = shared.count(*it) || m_made.count(*it) ? std::next(it) : m_missing.erase(it);
        for (auto it = m_missingSince.begin(); it != m_missingSince.end();)
            it = shared.count(it->first) ? std::next(it) : m_missingSince.erase(it);

        const float showDistance = ShowDistance();
        m_notHere.clear();
        for (auto& [ref, npc] : shared)
        {
            coop::Pose pose;
            float reach = m_entries.count(ref) || m_made.count(ref) ? showDistance + kShowMargin : showDistance;
            bool sampled = npc.motion.Sample(now, pose);
            if (coop::Pose newestSpot; npc.motion.Newest(newestSpot))
                m_lastHostSpot[ref] = {newestSpot, now};
            bool here = sampled && pose.space == myPose.space &&
                std::hypot(pose.x - myPose.x, pose.y - myPose.y) <= reach;
            if (m_missing.count(ref))
                if (TESObjectREFR* own = LookupRef(ref); own && IsActor(own) && !InventoryBusy(Find(ref)))
                {
                    LOG_INFO("NPCs: %s (%08X) is in our game now (its own cell loaded): our copy of the host's goes",
                        Name(own), ref);
                    if (m_made.count(ref))
                        Unmake(ref);
                    m_missing.erase(ref);
                }
            // one that belongs to a cell our game hasn't loaded isn't in our game at all, however near the host's
            // walked: a copy stands in for it, after a moment in which our own game may still load it
            if (!here || npc.dead || !npc.base || s_labOld || OursIsMade(ref) || LookupRef(ref))
                m_missingSince.erase(ref);
            else if (uint32_t& since = m_missingSince[ref]; !since)
                since = now;
            else if (now - since >= kMissingForMs)
            {
                LOG_INFO("NPCs: the host's %08X (%08X) isn't in our game (its own cell isn't loaded here), %.0f units "
                    "from us; making a copy", ref, npc.base, std::hypot(pose.x - myPose.x, pose.y - myPose.y));
                m_missing.insert(ref);
                m_missingSince.erase(ref);
            }
            bool made = OursIsMade(ref);
            TESObjectREFR* actor = here ? Find(ref) : nullptr;
            if (actor && (!IsActor(actor) || actor == Player() || standIns.IsStandIn(actor)))
                actor = nullptr;
            if (actor && !made && coop::CompareRolls(npc.rolled, RolledAs(actor)) == coop::RollMatch::Different)
            {
                LOG_INFO("NPCs: %s (%08X) is %08X here but %08X in the host's game (each game rolls its own); "
                    "switched ours off, making a copy of the host's", Name(actor), ref, RolledAs(actor), npc.rolled);
                SwitchOffForCopy(ref, actor);
                made = true;
                actor = nullptr;
            }
            if (!here && sampled && pose.space == myPose.space)
                m_notHere[ref] = "further away than NPCs are shown";
            if (made && !here)
            {
                if (m_made.count(ref))
                    Unmake(ref);
                continue;
            }
            // A copy only stands where our game has the place loaded: anywhere else the game unloads it at once, we made
            // another four times a second, and each came back as an enemy only we saw once we walked there (session of
            // 2026-12-23, some 310 of them). It can be near and still not loaded: the loaded cells follow us late.
            if (made && !s_labLoseCopies && !LoadedPlace(pose, myPose))
            {
                if (m_made.count(ref))
                    Unmake(ref);
                m_notHere[ref] = "in a place not loaded here";
                continue;
            }
            // the host's game hands an id it made while playing to a new NPC once the old one is gone, and that one
            // can be another NPC or roll (its own factions with it): ours is made again from the new one
            if (auto m = m_made.find(ref); actor && m != m_made.end() && (npc.base || npc.rolled) &&
                (m->second.hostBase != npc.base || m->second.hostRoll != npc.rolled) && !InventoryBusy(actor))
            {
                LOG_INFO("NPCs: the host's %08X is now %08X rolled as %08X (ours was made from %08X rolled as %08X); "
                    "making ours again", ref, npc.base, npc.rolled, m->second.hostBase, m->second.hostRoll);
                Unmake(ref);
                actor = nullptr;
            }
            if (made && !actor && !npc.dead)
                actor = Make(ref, npc, pose, now);
            auto it = m_entries.find(ref);
            if (!actor && here)
                m_notHere[ref] = made ? npc.dead ? "dead on the host, no copy made" :
                    m_made.size() >= coop::kMaxNpcs ? "too many copies already" : "its copy waits to be made" :
                    LookupRef(ref) ? "the NPC here isn't loaded, or isn't usable" : "no NPC with that reference here";
            if (!actor)
            {
                if (it != m_entries.end() && !stillHere(ref))
                    Release(ref);
                else if (it != m_entries.end() && sampled && pose.space == myPose.space && !made)
                {
                    coop::Pose newest = pose;
                    npc.motion.Newest(newest);
                    if (TESObjectREFR* ours = Find(ref); ours && IsActor(ours) && newest.space == myPose.space)
                    {
                        LOG_DEBUG("NPCs: %s (%08X) went out of our view in the host's game (to %.0f, %.0f): ours too",
                            Name(ours), ref, newest.x, newest.y);
                        Release(ref);
                        if (s_labOld || LoadedPlace(newest, myPose))
                            Move(ours, newest);
                        else if (IsEnabled(ours))
                            HideAway(ref, ours, newest);
                    }
                }
                continue;
            }

            if (m_hidden.count(ref))   // switched off by us; ShowHidden brings it back
                continue;
            if (!IsEnabled(actor))
            {
                SwitchedOff& off = m_switchedOff[ref];
                m_notHere[ref] = "switched off here";
                if (!off.since)
                    off.since = now;
                else if (now - off.since >= kSwitchOnAfterMs && now - npc.heardAt <= kSwitchOnHeardMs &&
                    off.tries < kMaxSwitchOns && coop::IsDue(now, off.nextTry))
                {
                    off.nextTry = now + kSwitchOnEveryMs;
                    ++off.tries;
                    SetEnabled(actor, true);
                    LOG_INFO("NPCs: %s (%08X) was switched off here, not in the host's game; switched it on%s",
                        Name(actor), ref, off.tries == kMaxSwitchOns ? " (the last try: something keeps switching it "
                        "off here)" : "");
                }
                continue;
            }
            if (auto off = m_switchedOff.find(ref); off != m_switchedOff.end())
                off->second.since = 0;

            if (IsDead(actor))
            {
                uint32_t& diedAt = m_localDeaths[ref];
                if (!diedAt)
                {
                    diedAt = now;
                    if (!npc.dead)
                    {
                        TESObjectREFR* killer = KillerOf(actor);
                        LOG_INFO("NPCs: %s (%08X) died here, alive in the host's game: killed by %s (%08X) with %08X",
                            Name(actor), ref, killer == Player() ? "us" : killer ? Name(killer) : "no one",
                            RefId(killer), killer && IsActor(killer) ? HeldWeaponId(killer) : 0);
                    }
                }
                if (!m_piled.count(ref) && now - diedAt < 4000)
                    if (uint8_t kind = PileKind(actor))
                    {
                        m_piled.insert(ref);
                        if (npc.pile != kind)
                            coop.ReportPile(ref, kind);
                        LOG_DEBUG("NPCs: our copy of %08X turned to %s here", ref, kind == net::kPileGoo ? "goo" : "ash");
                    }
            }
            else if (m_localDeaths.erase(ref))
                m_piled.erase(ref);

            if (npc.dead)
            {
                coop::CopyKill& kill = m_killed[ref];
                int lifeBefore = LifeState(actor);
                bool aiRunning = AiThreadsRunning();
                static bool s_saidFlag = false;
                if (!s_saidFlag)
                {
                    s_saidFlag = true;
                    LOG_INFO("Frame: the AI threads' flag read %d in our frame code (thread %lu)", aiRunning,
                        GetCurrentThreadId());
                }
                bool pocketsOpen = !IsDead(actor) && InventoryBusy(actor);
                if (pocketsOpen)
                    CloseScreenForChange("They were killed in the host's game");
                switch (aiRunning || pocketsOpen ? coop::CopyKill::Do::Nothing : kill.Step(now, IsDead(actor)))
                {
                case coop::CopyKill::Do::Unprotect:
                    Unprotect(actor);
                    if (kill.Tries() > 1)
                        LOG_INFO("NPCs: our copy of %s (%08X) didn't stay dead (life state %d); killing it again (try %d "
                            "of %d)", Name(actor), ref, lifeBefore, kill.Tries(), coop::CopyKill::kMaxTries);
                    break;
                case coop::CopyKill::Do::Kill:
                    KillPlain(actor);
                    ++m_kills;
                    LOG_DEBUG("NPCs: %s (%08X) died on the host; killed our copy (life state %d -> %d; limbs gone there "
                        "%04X, not cut here)", Name(actor), ref, lifeBefore, LifeState(actor), npc.limbs);
                    break;
                case coop::CopyKill::Do::GiveUp:
                    LOG_WARN("NPCs: our copy of %s (%08X) doesn't stay dead here (life state %d after %d kills); left "
                        "alone", Name(actor), ref, lifeBefore, coop::CopyKill::kMaxTries);
                    break;
                default:
                    if (aiRunning && !m_saidAiRunning)
                    {
                        m_saidAiRunning = true;
                        LOG_WARN("NPCs: the game's AI threads were running when we came to kill %08X; waiting", ref);
                    }
                    break;
                }
                if (it != m_entries.end())
                    Release(ref);
                if (npc.pile && IsDead(actor) && !m_piled.count(ref))
                {
                    MakePile(actor, npc.pile);
                    m_piled.insert(ref);
                    LOG_DEBUG("NPCs: %s (%08X) turned to %s on the host: ours too", Name(actor), ref,
                        npc.pile == net::kPileGoo ? "goo" : "ash");
                }
                if (IsDead(actor) && !pocketsOpen)
                    ArmBody(ref, actor, npc.weapon, now);
                continue;
            }
            m_killed.erase(ref);
            m_armedBodies.erase(ref);
            if (!IsDead(actor))
                m_revives.erase(ref);
            if (!IsDead(actor) && !IsKnockedOut(actor))
                m_nextRevive.erase(ref);
            if (IsDead(actor))
            {
                coop::CopyRevive& revive = m_revives[ref];
                bool persistent = (actor->flags & layout::kRefPersistent) != 0;
                switch (revive.Step(now, m_made.count(ref) != 0, !persistent, GearBusy(actor), AiThreadsRunning()))
                {
                case coop::CopyRevive::Do::Remake:
                    LOG_INFO("NPCs: our copy of %s (%08X) is dead but the host's is alive; making a new copy",
                        Name(actor), ref);
                    Unmake(ref);
                    break;
                case coop::CopyRevive::Do::SwitchOff:
                    LOG_INFO("NPCs: %s (%08X) stays dead here after %d tries (alive on the host); switched ours off, "
                        "making a copy of the host's", Name(actor), ref, revive.Tries());
                    SwitchOffForCopy(ref, actor);
                    break;
                case coop::CopyRevive::Do::GiveUp:
                    LOG_WARN("NPCs: %s (%08X) stays dead here after %d tries (alive on the host); it can't be switched "
                        "off (persistent), so it's left dead here", Name(actor), ref, revive.Tries());
                    break;
                case coop::CopyRevive::Do::Resurrect:
                    LOG_INFO("NPCs: %s (%08X) is dead here but alive on the host (health %.0f / %.0f there); bringing "
                        "it back (try %d of %d)", Name(actor), ref, npc.health, npc.maxHealth, revive.Tries(),
                        coop::CopyRevive::kMaxTries);
                    ++m_deadHere;
                    Resurrect(actor);
                    if (it != m_entries.end())
                        it->second.hostHealth = -1;
                    break;
                default:
                    break;
                }
                continue;
            }
            if (npc.down)
                continue;
            if (IsKnockedOut(actor))
            {
                auto due = m_nextRevive.find(ref);
                if (due == m_nextRevive.end())
                    m_nextRevive[ref] = now + kReviveAfterMs;
                else if (coop::IsDue(now, due->second))
                {
                    LOG_INFO("NPCs: %s (%08X) is knocked out here but up on the host; waking it", Name(actor), ref);
                    m_nextRevive[ref] = now + kReviveEveryMs;
                    ++m_deadHere;
                    WakeUp(actor);
                    if (it != m_entries.end())
                        it->second.hostHealth = -1;
                }
                continue;
            }

            if (it == m_entries.end())
            {
                if (m_entries.size() >= coop::kMaxNpcs)
                {
                    if (!m_warnedFull)
                        LOG_WARN("NPCs: copying %zu already; the rest are left to their own AI", coop::kMaxNpcs);
                    m_warnedFull = true;
                    continue;
                }
                it = m_entries.emplace(ref, Entry{}).first;
                char who[96];
                snprintf(who, sizeof(who), "%s (%08X)", Name(actor), ref);
                it->second.puppet.Start(who, kPuppetStatsEveryMs);
                if (s_labSteps & 8)
                    SetCombatOff(actor, true);
                LOG_DEBUG("NPCs: copying %s", who);
            }
            Entry& e = it->second;

            coop::Pose current;
            if (!GetPose(actor, current) || current.space != pose.space ||
                std::hypot(current.x - pose.x, current.y - pose.y) > coop::kTeleportDistance)
            {
                if (coop::IsDue(now, e.nextBringAt))
                {
                    e.nextBringAt = now + kBringEveryMs;
                    BringToPlayer(actor);
                    Move(actor, pose);
                    ++m_brought;
                }
                continue;
            }
            // the host's health is set when it changes, and again when ours has gone its own way for a while (a
            // new copy's stats settling, or a hit in our game alone): otherwise ours stayed off until the host's
            // next change. Set before the copy has a model too: health needs none
            bool hostChanged = npc.health != e.hostHealth;
            if (hostChanged || coop::IsDue(now, e.nextHealthCheck))
            {
                e.nextHealthCheck = now + kHealthCheckEveryMs;
                float max = MaxHealth(actor), health = Health(actor);
                bool off = std::fabs(max - npc.maxHealth) > 0.5f || std::fabs(npc.health - health) >= 0.5f;
                if (!off || hostChanged)
                    e.healthOffSince = 0;
                else if (!e.healthOffSince)
                    e.healthOffSince = now ? now : 1;
                bool drifted = e.healthOffSince && now - e.healthOffSince >= kHealthOffForMs;
                if (hostChanged || drifted)
                {
                    if (drifted)
                    {
                        ++m_healthDrifts;
                        LOG_DEBUG("NPCs: %s (%08X) went to health %.0f / %.0f here, %u ms after we set it; the "
                            "host's is %.0f / %.0f: set again", Name(actor), ref, health, max,
                            now - e.healthSetAt, npc.health, npc.maxHealth);
                    }
                    if (std::fabs(max - npc.maxHealth) > 0.5f)
                    {
                        if (e.ownMaxHealth == 0)
                            e.ownMaxHealth = max;
                        SetMaxHealth(actor, npc.maxHealth);
                    }
                    float change = npc.health - Health(actor);
                    if (std::fabs(change) >= 0.5f)
                    {
                        ChangeHealth(actor, change);
                        ++m_healthSets;
                    }
                    e.hostHealth = npc.health;
                    e.healthOffSince = 0;
                    e.healthSetAt = now;
                }
            }
            if (!Is3DLoaded(actor))
            {
                // a copy in view that the game hasn't given a model: nothing below moves it, so it stood where it was
                // made; putting it where the host's is again makes the game load it
                if (!e.no3DSince)
                    e.no3DSince = now ? now : 1;
                else if (now - e.no3DSince >= kNo3DForMs && coop::IsDue(now, e.nextBringAt))
                {
                    e.nextBringAt = now + kNo3DBringEveryMs;
                    LOG_DEBUG("NPCs: %s (%08X) has had no model here for %u ms, though in view: moved it to the host's "
                        "again", Name(actor), ref, now - e.no3DSince);
                    BringToPlayer(actor);
                    Move(actor, pose);
                    ++m_no3DMoves;
                }
                continue;
            }
            e.no3DSince = 0;
            if (coop::IsDue(now, e.nextSitCheck))
            {
                e.nextSitCheck = now + kSitCheckEveryMs;
                uint8_t flags;
                int sitting;
                Stance(actor, flags, sitting);
                bool sittingDown = sitting == 1 || sitting == 2;
                if (npc.sitting || sitting < 1 || sitting > 4)
                    e.sittingSince = 0;
                else if (!e.sittingSince && !sittingDown)
                    e.sittingSince = now;
                else if (sittingDown || now - e.sittingSince >= kStandAfterMs)
                {
                    LOG_DEBUG("NPCs: %08X %s here but not on the host; moving it out of its seat", ref,
                        sittingDown ? "sits down" : "sits");
                    e.sittingSince = 0;
                    BringToPlayer(actor);
                    Move(actor, pose);
                    ++m_stoodUp;
                    continue;
                }
            }
            e.puppet.Update(actor, pose, now);

            bool settled = true;
            if (made)
            {
                auto m = m_made.find(ref);
                if (m != m_made.end())
                {
                    if (!m->second.loadedAt)
                        m->second.loadedAt = now;
                    settled = now - m->second.loadedAt >= kSettleMs;
                }
            }
            bool pockets = InventoryBusy(actor) || (m_trading && RefId(actor) == m_trading);
            if (settled && !pockets && npc.gearChanges && coop::IsDue(now, e.nextGearCheck))
            {
                e.nextGearCheck = now + kGearEveryMs;
                if (e.gearChanges != npc.gearChanges)
                {
                    e.gearChanges = npc.gearChanges;
                    e.dressings = 0;
                }
                std::vector<net::WornItem> worn = WornGear(actor);
                if (worn != npc.gear && e.dressings < kMaxDressings)
                {
                    ++e.dressings;
                    size_t takenOut = 0, putOn = 0;
                    if (s_labSteps & 2)
                        for (const net::WornItem& h : npc.gear)
                            if (std::find(worn.begin(), worn.end(), h) == worn.end() && Wear(actor, h))
                                ++putOn;
                    if (s_labSteps & 1)
                        for (const net::WornItem& w : worn)
                            if (std::none_of(npc.gear.begin(), npc.gear.end(),
                                [&](const net::WornItem& h) { return h.item == w.item; }))
                            {
                                RemoveItem(actor, w.item);
                                ++takenOut;
                            }
                    ++m_dressed;
                    LOG_DEBUG("NPCs: dressed our copy of %08X like the host's (%zu items; put on %zu, took out %zu)",
                        ref, npc.gear.size(), putOn, takenOut);
                }
                else if (worn != npc.gear && e.dressings == kMaxDressings)
                {
                    ++e.dressings;
                    LOG_INFO("NPCs: our copy of %08X still wears something else than the host's after %u tries", ref,
                        kMaxDressings);
                }
            }
            if (npc.weapon != e.weapon)
                e.weaponGifts = 0;
            if (settled && !pockets && (npc.weapon != e.weapon || coop::IsDue(now, e.nextWeaponCheck)))
            {
                e.weapon = npc.weapon;
                e.nextWeaponCheck = now + kWeaponCheckEveryMs;
                if (npc.weapon && e.weaponGifts < kMaxWeaponGifts && e.allGifts < kMaxGiftsPerCopy &&
                    (s_labSteps & 4) && !(HeldWeaponId(actor) == npc.weapon && HoldsHarmless(actor)) &&
                    AddAndEquip(actor, npc.weapon, &e.rounds))
                {
                    ++e.weaponGifts;
                    if (++e.allGifts == kMaxGiftsPerCopy)
                        LOG_WARN("NPCs: gave %08X %u weapons; no more (the host keeps changing them?)", ref,
                            kMaxGiftsPerCopy);
                    if (e.gaveWeapon && e.gaveWeapon != npc.weapon)
                        RemoveItem(actor, e.gaveWeapon);
                    e.gaveWeapon = npc.weapon;
                    ++m_weapons;
                    LOG_DEBUG("NPCs: %08X now holds %08X", ref, npc.weapon);
                }
            }
            if (npc.idle != e.idle)
            {
                e.idle = npc.idle;
                if (npc.idle && !(pose.flags & coop::Pose::kWeaponOut) && PlayIdle(actor, npc.idle))
                {
                    ++m_idles;
                    LOG_DEBUG("NPCs: %08X plays idle %08X", ref, npc.idle);
                }
            }
        }
    }

    void Npcs::Attack(uint32_t ref, uint8_t shots, bool reload, bool release)
    {
        TESObjectREFR* actor = m_entries.count(ref) ? Find(ref) : nullptr;
        if (OursIsMade(ref))
        {
            auto m = m_made.find(ref);
            if (m == m_made.end() || !m->second.loadedAt || GetTickCount() - m->second.loadedAt < kSettleMs)
                actor = nullptr;
        }
        if (!actor || !IsActor(actor) || IsDead(actor) || !Is3DLoaded(actor))
        {
            ++m_attacksNotShown;
            return;
        }
        if (!(StanceFlags(actor) & coop::Pose::kWeaponOut))
        {
            ++m_attacksNotShown;
            if (InScriptAnimation(actor))
                StopIdle(actor);
            SetAlert(actor, true);
            SetWeaponOut(actor, true);
            LOG_DEBUG("NPCs: %08X didn't attack (%u shots): its weapon isn't out; drawing it", ref, shots);
            return;
        }
        if (InScriptAnimation(actor))
            StopIdle(actor);
        if (shots)
        {
            PlayNpcAttack(actor, shots);
            ++m_attacksShown;
            LOG_DEBUG("NPCs: %08X attacks (%u shots)", ref, shots);
        }
        if (reload)
        {
            if (Reload(actor, 1))
                ++m_reloadsShown;
            LOG_DEBUG("NPCs: %08X reloads", ref);
        }
        if (release)
        {
            ReleaseNpcThrow(actor);
            LOG_DEBUG("NPCs: %08X's throw left its hand", ref);
        }
    }

    void Npcs::Release(uint32_t ref)
    {
        auto it = m_entries.find(ref);
        if (it == m_entries.end())
            return;
        if (TESObjectREFR* actor = Find(ref); actor && IsActor(actor))
        {
            it->second.puppet.Release(actor);
            SetAlert(actor, false);
            SetCombatOff(actor, false);
            if (it->second.ownMaxHealth > 0)
                SetMaxHealth(actor, it->second.ownMaxHealth);
            TakeBack gifts{RefId(actor), it->second.gaveWeapon, std::move(it->second.rounds)};
            if (gifts.weapon || !gifts.rounds.Empty())
            {
                if (!GearBusy(actor))
                    TakeBackGifts(actor, gifts);
                else if (m_takeBacks.size() < kMaxTakeBacks)
                {
                    m_takeBacks.push_back(std::move(gifts));
                    LOG_DEBUG("NPCs: %08X's body is open on our screen, or its model is loading: what we gave it is taken back after that",
                        ref);
                }
            }
        }
        LOG_DEBUG("NPCs: %08X is back to its own AI", ref);
        m_entries.erase(it);
    }

    void Npcs::SwitchOffForCopy(uint32_t ref, TESObjectREFR* ours)
    {
        Release(ref);
        SwitchOffOriginal(ours);
        m_rerolled[ref] = 0;
        m_killed.erase(ref);
        m_nextRevive.erase(ref);
        m_revives.erase(ref);
        m_switchedOff.erase(ref);
        m_localDeaths.erase(ref);
        m_piled.erase(ref);
    }

    // The next three are by LoAlCo (https://github.com/LoAlCo/NewVegasCoop, 797b9ea), changed a little here.
    void Npcs::SwitchOffOriginal(TESObjectREFR* own)
    {
        if (TESObjectREFR* parent = TopEnableParent(own))
        {
            ForceEnabled(own, false);
            LOG_INFO("NPCs: our %s (%08X) has enable parent %08X, which the game's Disable refuses; switched it off "
                "past it", Name(own), RefId(own), RefId(parent));
        }
        else
            SetEnabled(own, false);
    }

    void Npcs::PutBackOriginal(uint32_t ref)
    {
        coop::KeptOff::Gone gone = m_keptOff.Forget(ref);
        TESObjectREFR* own = LookupRef(ref);
        if (!own || !IsActor(own))
            return;
        if (gone.frozen)
        {
            SetGhost(own, gone.wasGhost);
            SetCombatOff(own, false);
        }
        if (!EnableParentWantsOn(own))
            return;
        if (TopEnableParent(own))
            ForceEnabled(own, true);
        else
            SetEnabled(own, true);
    }

    void Npcs::KeepOriginalsOff(uint32_t now)
    {
        for (const auto& [ref, freeSince] : m_rerolled)
        {
            TESObjectREFR* own = LookupRef(ref);
            if (!own || !IsActor(own))
                continue;
            switch (m_keptOff.Look(ref, now, IsEnabled(own)))
            {
            case coop::KeepOff::SwitchOff:
                LOG_DEBUG("NPCs: our %08X came back on though the host's copy stands for it; switching it off again",
                    ref);
                SwitchOffOriginal(own);
                break;
            case coop::KeepOff::Freeze:
                m_keptOff.NoteGhost(ref, IsGhost(own));
                SetCombatOff(own, true);
                SetGhost(own, true);
                LOG_WARN("NPCs: our %s (%08X) won't stay switched off (the host's copy stands for it); made it "
                    "harmless instead: it can't fight or be hit", Name(own), ref);
                break;
            case coop::KeepOff::Nothing:
                break;
            }
        }
    }

    bool Npcs::OursIsMade(uint32_t ref) const
    {
        return net::IsMadeWhilePlaying(ref) || m_rerolled.count(ref) || m_missing.count(ref);
    }

    TESObjectREFR* Npcs::Find(uint32_t ref) const
    {
        if (!OursIsMade(ref))
            return LookupRef(ref);
        auto it = m_made.find(ref);
        return it == m_made.end() ? nullptr : LookupRef(it->second.localId);
    }

    TESObjectREFR* Npcs::Make(uint32_t ref, const coop::RemoteNpc& npc, const coop::Pose& pose, uint32_t now)
    {
        if (m_made.count(ref))
        {
            const Made& old = m_made[ref];
            LOG_INFO("NPCs: our copy of %08X is gone; making another", ref);
            m_lost[old.localId] = {old.ourBase, old.hostRoll};
            m_made.erase(ref);
            m_entries.erase(ref);
            uint32_t& wait = m_remakeAt[ref];
            bool again = wait && now - wait < kRemakeEveryMs;   // the one before it went just as fast
            wait = again ? now + kRemakeEveryMs : now;
        }
        if (auto wait = m_remakeAt.find(ref); wait != m_remakeAt.end() && !s_labLoseCopies && !coop::IsDue(now, wait->second))
            return nullptr;
        if (m_made.size() >= coop::kMaxNpcs || !coop::IsDue(now, m_nextMakeAt))
            return nullptr;
        m_nextMakeAt = now + kMakeEveryMs;
        constexpr bool kBuildLevelledCopies = true;
        coop::CopyRecipe recipe = coop::MakeCopyFrom(npc.base, npc.rolled,
            kBuildLevelledCopies && TakesFromLevelledList(npc.base));
        uint32_t from = recipe.from;
        if (recipe.withRoll)
        {
            from = LevelledBaseFor(recipe.from, recipe.withRoll);
            if (!from)
            {
                LOG_WARN("NPCs: couldn't build %08X with the host's roll %08X; making the copy of the roll alone",
                    recipe.from, recipe.withRoll);
                from = recipe.withRoll;
            }
        }
        TESObjectREFR* actor = TakeParked(from);
        bool reused = actor != nullptr;
        if (!actor)
            actor = PlaceActor(from);
        if (!actor)
        {
            LOG_WARN("NPCs: couldn't make a copy of the host's %08X from %08X (not an NPC or creature here: mods "
                "differ?)", ref, from);
            m_nextMakeAt = now + 5000;
            return nullptr;
        }
        Move(actor, pose);
        if (reused)
            SetEnabled(actor, true);
        Made m;
        m.localId = RefId(actor);
        m.ourBase = actor->baseForm ? actor->baseForm->refID : 0;
        m.from = from;
        m.hostBase = npc.base;
        m.hostRoll = npc.rolled;
        m_made[ref] = m;
        ++m_madeCount;
        LOG_DEBUG("NPCs: %s %08X %s, our copy of the host's %08X (from %08X)", reused ? "reused parked" : "made",
            RefId(actor), Name(actor), ref, from);
        return actor;
    }

    // The weapon the host's body has on, on ours too. Ours had a harmless copy on while it lived, taken back since; its
    // own comes with what the host's body holds, just after it died.
    void Npcs::ArmBody(uint32_t ref, TESObjectREFR* body, uint32_t weapon, uint32_t now)
    {
        ArmedBody& a = m_armedBodies[ref];
        if (a.weapon != weapon)
            a = {weapon, now + kArmBodyEveryMs, 0};
        if (!weapon || a.looks >= kArmBodyLooks || !coop::IsDue(now, a.nextTry) || GearBusy(body))
            return;
        a.nextTry = now + kArmBodyEveryMs;
        ++a.looks;
        if (HeldWeaponId(body) == weapon)
            return;
        EquipOwn(body, weapon);
        LOG_DEBUG("NPCs: the body %08X has %08X on in the host's game: ours too (look %d; has %08X on now)", ref, weapon,
            a.looks, HeldWeaponId(body));
    }

    void Npcs::TakeBackGifts(TESObjectREFR* actor, TakeBack& gifts)
    {
        if (gifts.weapon)
            RemoveItem(actor, gifts.weapon);
        int32_t rounds = 0;
        for (const auto& [ammo, count] : gifts.rounds.TakeBack(
                 [&](uint32_t id) { TESForm* f = LookupForm(id); return f ? ItemCount(actor, f) : 0; }))
        {
            ChangeItem(actor, ammo, -count);
            rounds += count;
        }
        if (rounds)
            LOG_DEBUG("NPCs: took back the %d rounds we gave %08X", rounds, RefId(actor));
    }

    void Npcs::StartTrading(uint32_t ourRef)
    {
        m_trading = ourRef;
        TESObjectREFR* actor = LookupRef(ourRef);
        auto it = m_entries.find(HostRefOf(ourRef));
        if (!actor || it == m_entries.end())
            return;
        Entry& e = it->second;
        TakeBack gifts{ourRef, e.gaveWeapon, std::move(e.rounds)};
        e.rounds = {};
        TakeBackGifts(actor, gifts);
        // once the screen has closed it's armed and dressed again, whatever it was given or lost
        e.weapon = e.gaveWeapon = 0;
        e.weaponGifts = e.dressings = 0;
        if (e.allGifts)
            --e.allGifts;
        e.nextWeaponCheck = e.nextGearCheck = 0;
    }

    bool Npcs::SharesLiving(uint32_t ref) const
    {
        TESObjectREFR* actor = m_watched.count(ref) ? LookupRef(ref) : nullptr;
        return actor && IsActor(actor) && !IsDead(actor);
    }

    void Npcs::TakeBackWhenClosed()
    {
        if (m_takeBacks.empty())
            return;
        for (auto it = m_takeBacks.begin(); it != m_takeBacks.end();)
        {
            TESObjectREFR* actor = LookupRef(it->ourRef);
            if (GearBusy(actor))
            {
                ++it;
                continue;
            }
            if (actor && IsActor(actor))
                TakeBackGifts(actor, *it);
            it = m_takeBacks.erase(it);
        }
    }

    void Npcs::Unmake(uint32_t ref)
    {
        TESObjectREFR* actor = Find(ref);
        auto made = m_made.find(ref);
        uint32_t from = made != m_made.end() ? made->second.from : 0;
        Release(ref);
        if (actor)
            Park(actor, from);
        else if (made != m_made.end())   // unloaded with its place, as when we travelled away
            m_lost[made->second.localId] = {made->second.ourBase, made->second.hostRoll};
        m_made.erase(ref);
        m_killed.erase(ref);
        m_nextRevive.erase(ref);
        m_revives.erase(ref);
        m_localDeaths.erase(ref);
        m_piled.erase(ref);
        ++m_unmadeCount;
        LOG_DEBUG("NPCs: parked our copy of %08X", ref);
    }

    // A copy the game unloaded with its place is back once that place loads, and nothing of ours moves it any more
    void Npcs::ParkLost()
    {
        if (s_labLoseCopies)
            return;
        for (auto it = m_lost.begin(); it != m_lost.end();)
        {
            TESObjectREFR* actor = LookupRef(it->first);
            if (!actor)
            {
                ++it;
                continue;
            }
            // the game can have given the number to something else since
            if (IsActor(actor) && actor != Player() && !HostRefOf(it->first) && actor->baseForm &&
                (actor->baseForm->refID == it->second.base || (it->second.roll && RolledAs(actor) == it->second.roll)) &&
                IsEnabled(actor))
            {
                // The game switches it off a little later, and not at all if its place unloads first, as just after a
                // load: so it is ours to look for until it is off
                if (!it->second.told)
                    LOG_INFO("NPCs: %s (%08X), a copy of ours the game had unloaded, is back: switched off", Name(actor),
                        it->first);
                it->second.told = true;
                Park(actor, 0);
                ++it;
                continue;
            }
            it = m_lost.erase(it);
        }
    }

    void Npcs::KnowLost(const std::map<uint32_t, Lost>& saved)
    {
        if (!s_labLoseCopies)
            m_lost.insert(saved.begin(), saved.end());
    }

    bool Npcs::IsLeftover(TESObjectREFR* actor, const coop::Coop& coop, const StandIns& standIns) const
    {
        coop::LeftoverFacts f;
        f.ref = RefId(actor);
        if (s_labLoseCopies || !net::IsMadeWhilePlaying(f.ref) || !actor->baseForm)
            return false;
        coop::Pose at;
        if (!GetPose(actor, at))
            return false;
        coop::HostSide side = HostSideOf(f.ref, coop);
        f.base = actor->baseForm->refID;
        f.space = at.space;
        f.x = at.x;
        f.y = at.y;
        f.alive = !IsDead(actor);
        f.enabled = IsEnabled(actor);
        f.known = side.ourCopy || side.shared || actor == Player() || standIns.IsStandIn(actor);
        f.follows = IsTeammate(actor);
        return coop::IsLeftoverCopy(f);
    }

    void Npcs::CleanLeftovers(const coop::Coop& coop, uint32_t now, const StandIns& standIns)
    {
        if (!coop::IsDue(now, m_nextHoldLook))
            return;
        m_nextHoldLook = now + kHoldLookEveryMs;
        NearbyActors(m_nearby);
        std::vector<TESObjectREFR*> leftovers;
        for (TESObjectREFR* actor : m_nearby)
            if (IsLeftover(actor, coop, standIns))
                leftovers.push_back(actor);
        if (!coop::TakeLeftovers(leftovers.size(), false, m_heapSeen))
            return;
        m_heapSeen = true;
        SwitchOffLeftovers(leftovers);
    }

    // Switched off and kept, as every copy of ours that is done with (main.cpp, OnWorldLoaded: deleting them crashed)
    void Npcs::SwitchOffLeftovers(const std::vector<TESObjectREFR*>& leftovers)
    {
        std::string ids;
        uint32_t fresh = 0;
        for (TESObjectREFR* actor : leftovers)
        {
            // From here on ParkLost looks after it until it is off
            if (!m_lost.insert({RefId(actor), Lost{actor->baseForm->refID, RolledAs(actor), true}}).second)
                continue;
            char one[12];
            std::snprintf(one, sizeof(one), " %08X", RefId(actor));
            ids += one;
            ++fresh;
            Park(actor, 0);
        }
        if (!fresh)
            return;
        m_leftovers += fresh;
        LOG_INFO("NPCs: switched off %u copies of the host's NPCs an earlier version left in this save (%u since the "
            "start):%s", fresh, m_leftovers, ids.c_str());
    }

    TESObjectREFR* Npcs::BodyOf(uint32_t hostRef, uint32_t now) const
    {
        if (m_entries.count(hostRef))
            return nullptr;
        TESObjectREFR* actor = Find(hostRef);
        if (!actor || !IsActor(actor) || !IsDead(actor))
            return nullptr;
        if (auto made = m_made.find(hostRef); made != m_made.end() &&
            (!made->second.loadedAt || now - made->second.loadedAt < kSettleMs))
            return nullptr;
        for (const TakeBack& gifts : m_takeBacks)
            if (gifts.ourRef == RefId(actor))
                return nullptr;
        return actor;
    }

    uint32_t Npcs::HostRefOf(uint32_t ourRef) const
    {
        if (!net::IsMadeWhilePlaying(ourRef))
            return ourRef;
        for (auto& [hostRef, m] : m_made)
            if (m.localId == ourRef)
                return hostRef;
        return 0;
    }

    bool Npcs::CopiedFromHost(uint32_t ourRef) const
    {
        uint32_t hostRef = HostRefOf(ourRef);
        return hostRef && m_entries.count(hostRef);
    }

    std::vector<uint32_t> Npcs::MadeRefIds() const
    {
        std::vector<uint32_t> ids;
        for (auto& [_, m] : m_made)
            ids.push_back(m.localId);
        return ids;
    }

    void Npcs::ReleaseAll()
    {
        SetHostNpcs(false, {});
        ReleaseHolds();
        while (!m_made.empty())
            Unmake(m_made.begin()->first);
        while (!m_entries.empty())
            Release(m_entries.begin()->first);
        for (const auto& [ref, freeSince] : m_rerolled)
            PutBackOriginal(ref);
        m_rerolled.clear();
        m_missing.clear();
        m_missingSince.clear();
        m_hidden.clear();
        m_keptOff.Clear();
        m_killed.clear();
        m_armedBodies.clear();
        m_nextRevive.clear();
        m_revives.clear();
        m_switchedOff.clear();
    }

    void Npcs::Forget()
    {
        SetHostNpcs(false, {});
        m_holds.ReleaseAll();
        m_heldActors.clear();
        m_entries.clear();
        m_made.clear();
        m_lost.clear();
        m_heapSeen = false;
        m_remakeAt.clear();
        m_rerolled.clear();
        m_missing.clear();
        m_missingSince.clear();
        m_hidden.clear();
        m_keptOff.Clear();
        m_killed.clear();
        m_armedBodies.clear();
        m_nextRevive.clear();
        m_revives.clear();
        m_switchedOff.clear();
        for (auto it = m_localDeaths.begin(); it != m_localDeaths.end();)
            it = net::IsMadeWhilePlaying(it->first) ? m_localDeaths.erase(it) : std::next(it);
        for (auto it = m_piled.begin(); it != m_piled.end();)
            it = net::IsMadeWhilePlaying(*it) ? m_piled.erase(it) : std::next(it);
        m_watched.clear();
        m_bodies.Forget();
        m_trading = 0;
    }

    void Npcs::LogStats(uint32_t now, size_t shared)
    {
        if (!coop::IsDue(now, m_nextStats))
            return;
        bool first = m_nextStats == 0;
        m_nextStats = now + kStatsEveryMs;
        if (!first && m_shares)
            LOG_INFO("NPCs: %zu near us; looking for them took %.2f ms each time on average (%u times); shared %u "
                "attacks (shots and swings) and %u reloads", shared, m_shareMs / m_shares, m_shares, m_attacks,
                m_reloads);
        else if (!first)
            LOG_INFO("NPCs: copying %zu of the %zu the host shares; brought %u over from elsewhere; showed %u attacks "
                "(%u not shown) and %u reloads; killed %u; matched health %u times (%u after ours went "
                "its own way); played %u idles; gave %u "
                "weapons; stood up %u; brought back %u that died or fell here but not on the host; moved %u with no model "
                "(in 30 s); took %.2f ms a frame on average", m_entries.size(), shared, m_brought, m_attacksShown,
                m_attacksNotShown, m_reloadsShown, m_kills, m_healthSets, m_healthDrifts, m_idles, m_weapons, m_stoodUp,
                m_deadHere, m_no3DMoves,
                m_updates ? m_updateMs / m_updates : 0.0);
        if (!first && (m_madeCount || m_unmadeCount || !m_made.empty()))
            LOG_INFO("NPCs: %zu copies we made of ones the host's game made while playing or rolled differently "
                "(%zu of ours switched off for that); made %u, parked %u, dressed %u times (in 30 s); %zu parked now, "
                "%llu reused since the start", m_made.size(), m_rerolled.size(), m_madeCount, m_unmadeCount, m_dressed,
                std::get<0>(ParkedCounts()), std::get<2>(ParkedCounts()));
        if (!first && (m_holdsStarted || !m_heldActors.empty()))
            LOG_INFO("NPCs: holding %zu still that the host's game doesn't share (%u newly held in 30 s)",
                m_heldActors.size(), m_holdsStarted);
        m_holdsStarted = 0;
        m_madeCount = m_unmadeCount = m_dressed = 0;
        m_shareMs = m_updateMs = 0;
        m_shares = m_updates = m_brought = m_reloads = 0;
        m_attacks = m_attacksShown = m_attacksNotShown = m_kills = m_healthSets = m_healthDrifts = m_idles = 0;
        m_deadHere = m_weapons = m_stoodUp = m_reloadsShown = m_no3DMoves = 0;
    }
}
