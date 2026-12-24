// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/containers.h"

#include "coop/clock.h"
#include "coop/call_scan.h"
#include "game/addresses.h"
#include "game/far_interior.h"
#include "game/second_world.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/model_loading.h"
#include "game/npcs.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <set>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 250;
        constexpr uint32_t kMatchAfterCloseMs = 5000;
        constexpr int kBodiesALook = 3;
        constexpr int kBodyReadsALook = 8;
        constexpr int kBoxChecksALook = 2;
        constexpr uint32_t kBoxListMs = 2000;
        constexpr int kBoxReadsALook = 6;
        constexpr size_t kMaxSharedBoxes = 800;
        constexpr float kWatchRange = 800.0f;
        constexpr uint32_t kWatchListMs = 1000;
        constexpr size_t kMaxWatched = 8;

        bool Read(TESObjectREFR* ref, std::vector<net::ItemCount>& out, double& ms)
        {
            LARGE_INTEGER start, end, freq;
            QueryPerformanceCounter(&start);
            std::vector<Item> items;
            bool ok = Contents(ref, items);
            out.clear();
            for (const Item& i : items)
                out.push_back({i.id, i.count, i.health, i.mods});
            QueryPerformanceCounter(&end);
            QueryPerformanceFrequency(&freq);
            ms += 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
            return ok;
        }

        Containers* g_containers = nullptr;
        using CreateScreenFn = int(__cdecl*)(TESObjectREFR* ref, int mode);
        CreateScreenFn g_createScreen = nullptr;

        int __cdecl CreateScreenHook(TESObjectREFR* ref, int mode)
        {
            // 1, as if it had opened: the game stops asking, and we open it once the host has answered
            return g_containers && !g_containers->MayOpen(ref, mode) ? 1 : g_createScreen(ref, mode);
        }

        // the host's things a friend may put items in or take them from: boxes, bodies, and living NPCs it copies
        bool HostHolds(TESObjectREFR* ref, const Npcs& npcs)
        {
            return IsLootable(ref) || (ref && npcs.SharesLiving(RefId(ref)));
        }

        bool IsLivingActor(TESObjectREFR* ref) { return ref && IsActor(ref) && !IsDead(ref); }
    }

    bool Containers::InstallItemScreens(coop::Coop& coop, Npcs& npcs)
    {
        constexpr size_t kLook = 0x400;
        m_coop = &coop;
        m_npcs = &npcs;
        g_containers = this;
        if (g_createScreen)
            return true;
        long at = coop::FindOnlyCall(reinterpret_cast<const uint8_t*>(addr::kHandleQueuedMenuOpen), kLook,
            addr::kHandleQueuedMenuOpen, addr::kCreateContainerMenu);
        if (at < 0)
            return false;
        g_createScreen = reinterpret_cast<CreateScreenFn>(addr::kCreateContainerMenu);
        return HookCall(addr::kHandleQueuedMenuOpen + at, reinterpret_cast<const void*>(&CreateScreenHook)) != 0;
    }

    void Containers::Forget()
    {
        m_itemScreen.Reset();
        m_openRef = m_closedHeld = m_closedToMatch = 0;
        m_hostChanges.clear();
        if (m_npcs)
            m_npcs->StopTrading();
    }

    bool Containers::MayOpen(TESObjectREFR* ref, int mode)
    {
        if (!m_coop || !m_npcs || !m_coop->InGame() || m_coop->GetRole() != coop::Role::Friend ||
            (mode != kScreenSteal && mode != kScreenCompanion) || !IsLivingActor(ref))
            return true;
        if (!m_npcs->CopiedFromHost(RefId(ref)))
        {
            // the host's game doesn't share it: what we put in would never get there
            LOG_INFO("Containers: %s (%08X) isn't in the host's game here; its screen stays closed", Name(ref),
                RefId(ref));
            Notify("Not here yet: the host's game hasn't loaded them");
            return false;
        }
        return m_itemScreen.MayOpen(RefId(ref), mode, GetTickCount());
    }

    void Containers::ItemScreens(coop::Coop& coop, Npcs& npcs, uint32_t now, uint32_t openRef)
    {
        if (!m_itemScreen.Busy())
            return;
        TESObjectREFR* ref = LookupRef(m_itemScreen.Ref());
        uint32_t hostRef = ref ? npcs.HostRefOf(m_itemScreen.Ref()) : 0;
        if (!hostRef || !IsLivingActor(ref))
        {
            m_itemScreen.Reset();
            npcs.StopTrading();
            return;
        }
        switch (m_itemScreen.Step(now, coop.ContainerAnswered(), openRef))
        {
        case coop::ItemScreen::Do::AskHost:
            coop.ViewContainer(0);   // so that the host tells us afresh
            coop.ViewContainer(hostRef, false);
            break;
        case coop::ItemScreen::Do::Match:
        {
            npcs.StartTrading(RefId(ref));
            std::vector<net::ItemCount> local, fixes;
            if (Read(ref, local, m_readMs))
                fixes = coop.LookAtContainer(local, true);
            for (const net::ItemCount& f : fixes)
                if (IsItem(f.item))
                    ChangeItemNow(ref, f);
            if (Read(ref, local, m_readMs))
                coop.ContainerSettled(local);
            m_reads += 2;
            LOG_INFO("Containers: %s (%08X) holds what the host's does (%zu kinds of items changed); its screen may "
                "open", Name(ref), RefId(ref), fixes.size());
            break;
        }
        case coop::ItemScreen::Do::Open:
            OpenContainerScreen(ref, m_itemScreen.Mode());
            break;
        case coop::ItemScreen::Do::GiveUp:
            LOG_WARN("Containers: the host's game didn't say what %s (%08X) holds; the screen stays closed",
                Name(ref), RefId(ref));
            Notify("The host's game didn't answer: try again");
            coop.ViewContainer(0);
            break;
        case coop::ItemScreen::Do::Drop:
            LOG_WARN("Containers: %s's (%08X) screen didn't open", Name(ref), RefId(ref));
            npcs.StopTrading();
            break;
        case coop::ItemScreen::Do::Nothing:
            break;
        }
    }

    void Containers::Update(coop::Coop& coop, uint32_t now, Npcs& npcs)
    {
        if (!coop.InGame())
            return;
        if (QuantityPromptOpen())
        {
            if (!m_waitedForPrompt)
                LOG_DEBUG("Containers: waiting while a \"how many?\" prompt is open");
            m_waitedForPrompt = true;
            return;
        }
        m_waitedForPrompt = false;
        bool host = coop.GetRole() == coop::Role::Host;
        if (host)
            HostApply(coop, npcs);
        else
        {
            for (const net::ItemCount& r : coop.TakeItemRefunds())
            {
                ++m_refunds;
                if (InventoryBusy(Player()))
                    CloseScreenForChange(nullptr);
                WhenInventoryFree(Player(), [r](TESObjectREFR* player) {
                    ChangeItemNow(player, r);
                    LOG_INFO("Containers: %d of %08X (condition %d, mods %d) %s our inventory (someone got there "
                        "first)", r.count < 0 ? -r.count : r.count, r.item, r.health, r.mods,
                        r.count < 0 ? "taken back out of" : "given back to");
                    Notify(r.count < 0 ? "Someone else took that first" : "That couldn't go in there: given back");
                    RefreshItemList();
                });
            }

            TESObjectREFR* open = OpenContainer();
            uint32_t openRef = open ? RefId(open) : 0;
            ItemScreens(coop, npcs, now, openRef);
            if (openRef && openRef != m_openRef && npcs.IsHeld(openRef))
            {
                if (m_closedHeld != openRef)
                {
                    CloseMenu();
                    LOG_INFO("Containers: %s (%08X) is held here (not in the host's game here yet); its screen "
                        "closed", Name(open), openRef);
                    Notify("Not here yet: the host's game hasn't loaded them");
                    m_closedHeld = openRef;
                }
                openRef = 0;
            }
            else if (!openRef)
                m_closedHeld = 0;
            if (openRef != m_openRef)
            {
                if (TESObjectREFR* was = m_openRef ? LookupRef(m_openRef) : nullptr;
                    was && (IsLootable(was) || IsActor(was)))
                {
                    std::vector<net::ItemCount> items;
                    if (Read(was, items, m_readMs))
                    {
                        ++m_reads;
                        coop.ClosedContainer(items);
                    }
                    if (!m_itemScreen.Busy())
                        npcs.StopTrading();
                }
                m_openRef = openRef;
                m_nextLook = now;
            }
        }

        if (!coop::IsDue(now, m_nextLook))
            return;
        m_nextLook = now + kLookMs;
        if (host)
        {
            for (uint32_t refId : coop.ViewedContainers())
            {
                TESObjectREFR* ref = LookupRef(refId);
                std::vector<net::ItemCount> items;
                if (HostHolds(ref, npcs) && Read(ref, items, m_readMs))
                {
                    ++m_reads;
                    coop.SetContainerContents(refId, items);
                }
            }
            TESObjectREFR* open = OpenContainer();
            if (!open)
                open = CrosshairRef();
            if (IsLootable(open))
            {
                std::vector<net::ItemCount> items;
                if (Read(open, items, m_readMs))
                {
                    ++m_reads;
                    if (IsActor(open))
                        coop.SetBodyContents(RefId(open), items);
                    else
                        coop.SetContainerContents(RefId(open), items);
                }
            }
            ShareBoxes(coop, now);
        }
        else
        {
            Watch(coop, npcs, now);
            FriendLook(coop, npcs, now);
            GiveBodies(coop, npcs, now);
        }

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && (m_reads || m_changes || m_refunds || m_fixes || m_bodiesGiven || m_boxesPutBack))
                LOG_INFO("Containers: read %u times, %.3f ms on average; %u friends' changes done, %u refunded; "
                    "%u times matched to the host on aiming; %u bodies and boxes given the host's contents, %u boxes "
                    "put back to them", m_reads, m_reads ? m_readMs / m_reads : 0.0, m_changes, m_refunds, m_fixes,
                    m_bodiesGiven, m_boxesPutBack);
            if (m_nextLog && m_boxLists)
                LOG_INFO("Containers: sharing %zu boxes near us (%zu of them in interiors run for a friend; %zu read so "
                    "far); listing them took %.3f ms each time on average (%u times)", m_boxes.size(), m_farBoxes,
                    m_boxesRead.size(), m_boxListMs / m_boxLists,
                    m_boxLists);
            m_nextLog = now + 60000;
            m_readMs = m_boxListMs = 0;
            m_reads = m_changes = m_refunds = m_fixes = m_bodiesGiven = m_boxesPutBack = m_boxLists = 0;
        }
    }

    void Containers::HostApply(coop::Coop& coop, const Npcs& npcs)
    {
        for (coop::Coop::ItemChangeFrom& c : coop.TakeContainerChanges())
            m_hostChanges.push_back(std::move(c));
        if (m_hostChanges.empty())
            return;
        for (const coop::Coop::ItemChangeFrom& c : m_hostChanges)
            if (InventoryBusy(LookupRef(c.change.ref)))
            {
                CloseScreenForChange("Another player changed what's in here: open it again");
                return;
            }
        // an NPC or body whose model is on the way: all changes to it wait, in their order, until it is there
        std::map<uint32_t, bool> later;
        for (const coop::Coop::ItemChangeFrom& c : m_hostChanges)
            if (!later.count(c.change.ref))
                later[c.change.ref] = GearBusy(LookupRef(c.change.ref));
        std::vector<coop::Coop::ItemChangeFrom> changes, waiting;
        for (coop::Coop::ItemChangeFrom& c : m_hostChanges)
            (later[c.change.ref] ? waiting : changes).push_back(std::move(c));
        m_hostChanges = std::move(waiting);
        std::vector<uint32_t> bodies;
        // A trade moves items and caps together: when one of a friend's takes from a container can't be had here,
        // none of that friend's changes to it in this batch are done, so that caps never go without the goods
        std::set<std::pair<uint8_t, uint32_t>> refused;
        {
            std::map<std::pair<uint8_t, uint32_t>, std::vector<const net::ItemCount*>> groups;
            for (const coop::Coop::ItemChangeFrom& c : changes)
                groups[{c.playerId, c.change.ref}].push_back(&c.change.change);
            for (const auto& [key, wants] : groups)
            {
                bool caps = std::any_of(wants.begin(), wants.end(),
                    [](const net::ItemCount* w) { return w->item == ids::kCaps; });
                if (!caps || wants.size() < 2)
                    continue;
                std::vector<net::ItemCount> items;
                TESObjectREFR* ref = LookupRef(key.second);
                if (!HostHolds(ref, npcs) || !Read(ref, items, m_readMs))
                    continue;
                std::map<uint32_t, int64_t> takes;   // of an item in any condition, as PlanContainerTake takes them
                for (const net::ItemCount* w : wants)
                    if (w->count < 0)
                        takes[w->item] -= w->count;
                for (const auto& [item, count] : takes)
                    if (coop::TotalOf(items, item) < count)
                        refused.insert(key);
            }
        }
        for (const coop::Coop::ItemChangeFrom& c : changes)
        {
            const net::ItemCount& want = c.change.change;
            TESObjectREFR* ref = LookupRef(c.change.ref);
            bool locker = IsGearLocker(c.change.ref);
            // a kind made while playing (the Co-op Teleporter, other mods' own) means something else here, or nothing
            bool ok = HostHolds(ref, npcs) && IsItem(want.item) && !locker && !net::IsMadeWhilePlaying(want.item) &&
                !refused.count({c.playerId, c.change.ref});
            if (ok && std::find(bodies.begin(), bodies.end(), c.change.ref) == bodies.end())
                bodies.push_back(c.change.ref);
            if (locker)
                LOG_INFO("Containers: %s's change to gear locker %08X refused (each game's copy holds its own "
                    "player's gear)", coop.NameOf(c.playerId).c_str(), c.change.ref);
            net::ItemCount refund = want;
            refund.count = 0;
            if (want.count < 0 && (locker || !ok))
                refund.count = want.count;
            else if (want.count < 0)
            {
                coop::ContainerTake plan;
                std::vector<net::ItemCount> items, after;
                if (ok && Read(ref, items, m_readMs))
                    plan = coop::PlanContainerTake(items, want);
                else
                    plan.missing = -want.count;
                for (const net::ItemCount& remove : plan.removes)
                {
                    ChangeItemNow(ref, remove);
                    if (!remove.SameKind(want))
                        LOG_INFO("Containers: %s took %08X at condition %d (mods %d) from %08X; the host's is at %d "
                            "(mods %d), taken instead", coop.NameOf(c.playerId).c_str(), want.item, want.health,
                            want.mods, c.change.ref, remove.health, remove.mods);
                }
                if (plan.taken > 0 && Read(ref, after, m_readMs))
                {
                    int32_t stuck = coop::TotalOf(after, want.item) - (coop::TotalOf(items, want.item) - plan.taken);
                    if (stuck > 0)
                    {
                        LOG_WARN("Containers: %d of %08X stayed in %08X when taken by kind; taken by item", stuck,
                            want.item, c.change.ref);
                        ChangeItemNow(ref, {want.item, -stuck, net::kNoCondition, 0});
                    }
                }
                refund.count = -plan.missing;
            }
            else if (ok)
                ChangeItemNow(ref, want);
            else
                refund.count = want.count;
            ++m_changes;
            if (refund.count)
                ++m_refunds;
            LOG_DEBUG("Containers: %s %s %d of %08X %s %08X%s", coop.NameOf(c.playerId).c_str(),
                want.count < 0 ? "took" : "put", want.count < 0 ? -want.count : want.count, want.item,
                want.count < 0 ? "from" : "into", c.change.ref, refused.count({c.playerId, c.change.ref}) ?
                " (undone: part of a trade that couldn't be had here)" : refund.count ? " (some given back)" : "");
            coop.ContainerChangeDone(c.playerId, c.change.ref, c.change.seq, refund);
        }
        for (uint32_t id : bodies)
        {
            std::vector<net::ItemCount> items;
            if (TESObjectREFR* body = LookupRef(id); HostHolds(body, npcs) && Read(body, items, m_readMs))
            {
                ++m_reads;
                if (IsActor(body) && IsDead(body))
                    coop.SetBodyContents(id, items);
                else
                    coop.SetContainerContents(id, items);
            }
        }
    }

    bool Containers::ReadBox(coop::Coop& coop, uint32_t id)
    {
        std::vector<net::ItemCount> items;
        TESObjectREFR* box = LookupRef(id);
        if (!IsLootable(box) || IsActor(box) || !Read(box, items, m_readMs))
            return false;
        ++m_reads;
        coop.SetBodyContents(id, items);
        return true;
    }

    void Containers::ShareBoxes(coop::Coop& coop, uint32_t now)
    {
        if (coop::IsDue(now, m_nextBoxList))
        {
            m_nextBoxList = now + kBoxListMs;
            LARGE_INTEGER start, end, freq;
            QueryPerformanceCounter(&start);
            std::vector<TESObjectREFR*> nearby;
            ContainersNear(nearby, LoadedReach(), true);
            coop::Pose me, it;
            GetPose(Player(), me);
            std::vector<std::pair<float, uint32_t>> byDistance;
            m_farBoxes = 0;
            for (TESObjectREFR* box : nearby)
            {
                uint32_t id = RefId(box);
                if (net::IsMadeWhilePlaying(id) || IsGearLocker(id))
                    continue;
                bool away = GetPose(box, it) && it.space != me.space &&
                    (IsFarInterior(it.space) || IsSecondWorld(it.space));
                m_farBoxes += away;
                byDistance.push_back({away ? 0.0f : DistanceToPlayer(box), id});
            }
            std::sort(byDistance.begin(), byDistance.end());
            if (byDistance.size() > kMaxSharedBoxes)
                byDistance.resize(kMaxSharedBoxes);
            m_boxes.clear();
            std::set<uint32_t> read;
            for (const auto& [distance, id] : byDistance)
            {
                m_boxes.push_back(id);
                if (m_boxesRead.count(id))
                    read.insert(id);
            }
            m_boxesRead.swap(read);
            coop.SetSharedBoxes(m_boxes);
            QueryPerformanceCounter(&end);
            QueryPerformanceFrequency(&freq);
            m_boxListMs += 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
            ++m_boxLists;
        }
        int reads = 0;
        if (m_boxesRead.size() < m_boxes.size())
            for (uint32_t id : m_boxes)
            {
                if (reads >= kBoxReadsALook)
                    break;
                if (m_boxesRead.insert(id).second)
                {
                    ReadBox(coop, id);
                    ++reads;
                }
            }
        for (; reads < kBoxReadsALook && !m_boxes.empty(); ++reads)
            ReadBox(coop, m_boxes[m_boxTurn++ % m_boxes.size()]);
    }

    void Containers::GiveBodies(coop::Coop& coop, const Npcs& npcs, uint32_t now)
    {
        m_bodyRefs.clear();
        coop.BodiesWaiting(m_bodyRefs);
        m_giveOrder.clear();
        for (uint32_t hostRef : m_bodyRefs)
        {
            TESObjectREFR* ours = npcs.OurRefOf(hostRef);
            bool box = ours && !IsActor(ours);
            if ((box && !IsLootable(ours)) || IsGearLocker(hostRef))
                coop.ForgetBody(hostRef);
            else if (!box)
                m_giveOrder.push_back({-1.0f, hostRef});
            else if (Is3DLoaded(ours))
                m_giveOrder.push_back({DistanceToPlayer(ours), hostRef});
        }
        std::sort(m_giveOrder.begin(), m_giveOrder.end());
        int given = 0, reads = 0;
        for (const auto& [distance, hostRef] : m_giveOrder)
        {
            if (reads >= kBodyReadsALook || given >= kBodiesALook)
                break;
            bool box = distance >= 0;
            TESObjectREFR* body = box ? npcs.OurRefOf(hostRef) : npcs.BodyOf(hostRef, now);
            if (!body || GearBusy(body))   // it stays in the list, and gets its things once its model is there
                continue;
            std::vector<net::ItemCount> local, fixes;
            ++reads;
            if (!Read(body, local, m_readMs))
                continue;
            ++m_reads;
            if (!coop.BodyFixes(hostRef, local, fixes))
                continue;
            for (const net::ItemCount& f : fixes)
                if (IsItem(f.item))
                    ChangeItemNow(body, f);
            coop.BodyDone(hostRef);
            if (!fixes.empty() && Read(body, local, m_readMs))
                coop.WatchedSettled(hostRef, local);
            if (fixes.empty())
                continue;
            ++given;
            ++m_bodiesGiven;
            LOG_DEBUG("Containers: %s %08X (the host's %08X) given what the host's holds (%zu kinds of items "
                "changed)", box ? "box" : "body", RefId(body), hostRef, fixes.size());
        }
        for (int i = 0; i < kBoxChecksALook; ++i)
        {
            uint32_t hostRef = 0;
            if (!coop.NextBodyToCheck(hostRef))
                break;
            TESObjectREFR* box = npcs.OurRefOf(hostRef);
            if (!box || IsActor(box) || !IsLootable(box) || !Is3DLoaded(box) || IsGearLocker(hostRef) ||
                InventoryBusy(box))
                continue;
            std::vector<net::ItemCount> local, fixes;
            if (!Read(box, local, m_readMs))
                continue;
            ++m_reads;
            if (!coop.BodyFixes(hostRef, local, fixes) || fixes.empty())
                continue;
            for (const net::ItemCount& f : fixes)
                if (IsItem(f.item))
                    ChangeItemNow(box, f);
            if (Read(box, local, m_readMs))
                coop.WatchedSettled(hostRef, local);
            ++m_boxesPutBack;
            LOG_DEBUG("Containers: box %08X put back to what the host's holds (%zu kinds of items: our own game had "
                "changed it)", hostRef, fixes.size());
        }
    }

    void Containers::Watch(coop::Coop& coop, const Npcs& npcs, uint32_t now)
    {
        if (coop::IsDue(now, m_nextWatchList))
        {
            m_nextWatchList = now + kWatchListMs;
            std::vector<TESObjectREFR*> nearby, actors;
            ContainersNear(nearby, kWatchRange);
            NearbyActors(actors);
            for (TESObjectREFR* a : actors)
                if (a != Player() && IsLootable(a))
                    nearby.push_back(a);
            std::vector<std::pair<float, uint32_t>> byDistance;
            for (TESObjectREFR* ref : nearby)
                if (float d = DistanceToPlayer(ref); d <= kWatchRange)
                    byDistance.push_back({d, RefId(ref)});
            std::sort(byDistance.begin(), byDistance.end());
            m_watchList.clear();
            for (const auto& [distance, id] : byDistance)
                if (m_watchList.size() < kMaxWatched)
                    m_watchList.push_back(id);
        }
        std::vector<uint32_t> ids = m_watchList;
        if (TESObjectREFR* aimed = CrosshairRef(); IsLootable(aimed) &&
            std::find(ids.begin(), ids.end(), RefId(aimed)) == ids.end())
            ids.insert(ids.begin(), RefId(aimed));
        TESObjectREFR* open = OpenContainer();
        std::vector<coop::BoxContents> boxes;
        for (uint32_t id : ids)
        {
            TESObjectREFR* ref = LookupRef(id);
            uint32_t hostRef = IsLootable(ref) && ref != open ? npcs.HostRefOf(id) : 0;
            if (!hostRef || IsGearLocker(hostRef))
                continue;
            coop::BoxContents box{hostRef, {}};
            if (!Read(ref, box.second, m_readMs))
                continue;
            ++m_reads;
            boxes.push_back(std::move(box));
        }
        std::vector<net::ItemCount> mine;
        if (boxes.empty() || !Read(Player(), mine, m_readMs))
            boxes.clear();
        coop.WatchContainers(boxes, mine);
    }

    void Containers::FriendLook(coop::Coop& coop, const Npcs& npcs, uint32_t now)
    {
        if (m_itemScreen.Busy())
            return;   // the box we view is the one its screen waits for
        TESObjectREFR* open = OpenContainer();
        bool isOpen = open != nullptr;
        if (IsLivingActor(open))
        {
            // Our moves go to the host as with any box. What changes in the host's game meanwhile doesn't close the
            // screen (the NPC uses its items as we look): the host gives back what couldn't be done
            uint32_t npc = npcs.CopiedFromHost(RefId(open)) ? npcs.HostRefOf(RefId(open)) : 0;
            coop.ViewContainer(npc, true);
            std::vector<net::ItemCount> held;
            if (npc && Read(open, held, m_readMs))
            {
                ++m_reads;
                coop.LookAtContainer(held, false);
            }
            return;
        }
        if (!open && m_closedToMatch)
        {
            TESObjectREFR* aimed = CrosshairRef();
            TESObjectREFR* closed = coop::IsDue(now, m_closedUntil) ? nullptr : LookupRef(m_closedToMatch);
            if (closed && !(aimed && aimed != closed && IsLootable(aimed)))
                open = closed;
            else
                m_closedToMatch = 0;
        }
        if (!open)
            open = MerchantContainerOf(DialoguePartner());
        if (!open)
            open = CrosshairRef();
        uint32_t hostRef = open && IsLootable(open) ? npcs.HostRefOf(RefId(open)) : 0;
        if (hostRef && IsGearLocker(hostRef))
            hostRef = 0;
        coop.ViewContainer(hostRef, isOpen);
        if (!hostRef)
            return;
        std::vector<net::ItemCount> local;
        if (!Read(open, local, m_readMs))
            return;
        ++m_reads;
        std::vector<net::ItemCount> fixes = coop.LookAtContainer(local, !isOpen);
        if (fixes.empty())
            return;
        if (isOpen || InventoryBusy(open))
        {
            CloseScreenForChange("The host's game holds something else in here: open it again");
            m_closedUntil = now + kMatchAfterCloseMs;
            if (m_closedToMatch != RefId(open))
            {
                m_closedToMatch = RefId(open);
                LOG_INFO("Containers: %08X's screen closed: it holds something else in the host's game (%zu kinds "
                    "of items differ); matched once it has gone", RefId(open), fixes.size());
            }
            return;
        }
        if (GearBusy(open))   // its model is on the way: looked at again after that
            return;
        m_closedToMatch = 0;
        for (const net::ItemCount& f : fixes)
            if (IsItem(f.item))
                ChangeItemNow(open, f);
        ++m_fixes;
        coop.BodyDone(hostRef);
        if (Read(open, local, m_readMs))
        {
            coop.ContainerSettled(local);
            coop.WatchedSettled(hostRef, local);
        }
        LOG_DEBUG("Containers: %08X matched to the host's (%zu kinds of items changed)", RefId(open), fixes.size());
    }
}
