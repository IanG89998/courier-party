// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/second_world.h"
#include "game/built_cells.h"

#include "coop/other_worlds.h"
#include "game/addresses.h"
#include "game/cell_wait.h"
#include "game/far_cells.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/physics_check.h"
#include "game/sweep_check.h"
#include "game/scene_graph.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <utility>

namespace game
{
    namespace
    {
        // null for a world that isn't run (coop/other_worlds.h)
        const coop::OtherWorld* OtherWorldAt(uint32_t space, int steps)
        {
            static std::vector<std::string> s_order;   // the same for as long as the game runs
            if (s_order.empty())
                s_order = LoadOrder();
            return coop::FindOtherWorld(space, s_order, steps);
        }

        int StateOf(void* cell) { return reinterpret_cast<int(__thiscall*)(void*)>(layout::kCellState)(cell); }
        int CellOf(float v) { return static_cast<int>(std::floor(v / 4096.0f)); }

        // read by the game's loading threads too, through the hook below
        std::atomic<void*> g_world{nullptr};   // the worldspace whose cells get g_physics
        std::atomic<void*> g_physics{nullptr};

        std::map<uint32_t, void*> g_made;            // a physics world for each worldspace, made once and kept
        std::map<coop::Cell, void*> g_cells;         // attached by us
        std::vector<void*> g_leftover;               // detached as our player came in: unloaded once the grid is filled
        coop::OtherWorldRule g_rule;
        uint32_t g_changed = 0, g_nextLook = 0, g_nextCare = 0;
        uint32_t g_steps = 0;
        double g_stepMs = 0, g_stepMostMs = 0;

        uint32_t FreeMb()
        {
            MEMORYSTATUSEX m{sizeof(m)};
            GlobalMemoryStatusEx(&m);
            return static_cast<uint32_t>(m.ullAvailVirtual >> 20);
        }

        constexpr uint32_t kHeldScripts[] = {
            0x00163E9D,   // the Strip, VStripMQEventHolder: brings Vulpes or Alerio to the player, once
            0x001251F5,   // Freeside, VFSSilverRushPlayerGuardTrigger: moves the player to the Silver Rush's door
            0x001715B6,   // Freeside, VFSSilverRushFriskingTrigger: takes the player's weapons, sends them inside
        };

        std::string WorldName(uint32_t space)
        {
            const coop::OtherWorld* w = OtherWorldAt(space, coop::kOtherWorldSteps);
            return w ? w->name : "an outdoor world";
        }
        uint32_t WorldId() { void* w = g_world; return w ? static_cast<TESForm*>(w)->refID : 0; }

        using CellPhysicsFn = void*(__fastcall*)(void* cell, void*);
        CellPhysicsFn g_cellPhysicsNext = nullptr;

        // TESObjectCELL::GetbhkWorld: every use of a cell's physics world asks here
        void* __fastcall CellPhysicsHook(void* cell, void* edx)
        {
            void* world = g_world;
            if (world && cell && At<void*>(cell, layout::kCellWorldSpace) == world &&
                !(At<uint8_t>(cell, layout::kCellFlags) & 1))
                if (void* physics = g_physics)
                    return physics;
            return g_cellPhysicsNext(cell, edx);
        }

        void Hide(void* cell)
        {
            if (void* node = reinterpret_cast<void*(__thiscall*)(void*)>(layout::kCellNode)(cell))
                *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(node) + layout::kNiFlags) |= 1u;
        }

        void Show(void* cell)
        {
            if (void* node = reinterpret_cast<void*(__thiscall*)(void*)>(layout::kCellNode)(cell))
                *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(node) + layout::kNiFlags) &= ~1u;
        }

        void Unload(void* cell)
        {
            TESObjectREFR* player = Player();
            int state = StateOf(cell);
            if (state >= 5 || IsGridCell(cell) || (player && player->parentCell == cell))
                return;
            TakeCellOutOfBuffer(cell);
            reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kDataHandlerDeleteCell)(
                *reinterpret_cast<void**>(addr::kDataHandler), cell);
        }

        void UnloadLeftover()
        {
            while (!g_leftover.empty())   // one at a time: unloading one can make the game unload another
            {
                void* cell = g_leftover.back();
                g_leftover.pop_back();
                Unload(cell);
            }
        }

        void Detach(coop::Cell at, void* cell, bool unload)
        {
            g_cells.erase(at);   // first, as for the far cells: the calls below can unload it, or others of ours
            ++g_changed;
            int state = StateOf(cell);
            if (state == 5 || state == 6)
            {
                Show(cell);
                reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellDetach)(cell, true);
            }
            if (unload)
                Unload(cell);
            else
            {
                g_leftover.push_back(cell);
                if (state == 6)
                    NoteBuiltCell(cell);
            }
            LOG_DEBUG("Second world: cell %d, %d let go", at.first, at.second);
            CheckHavokHeap("a cell of the second world let go");
        }

        bool Attach(void* world, coop::Cell at, std::string& why)
        {
            void* cell = OutdoorCell(world, at.first, at.second, true);
            if (!cell)
                return why = "no such cell", false;
            int before = StateOf(cell);
            if (before == 5 || before == 6)
                return why = "the game has it attached", false;
            CheckHavokHeap("before attaching a cell of the second world");
            if (!AttachOutdoorCell(cell, at.first, at.second, g_physics, "Second world", why))
                return false;
            CheckHavokHeap("a cell of the second world attached");
            AttachCellLights(cell, false);
            Hide(cell);
            TakeCellOutOfBuffer(cell);
            int state = StateOf(cell);
            if (state != 6)
                return why = "its state is " + std::to_string(state) + " after attaching", false;
            g_cells[at] = cell;
            ++g_changed;
            return true;
        }

        bool Start(uint32_t space, const coop::FriendAway& around)
        {
            TESForm* world = LookupForm(space);
            if (!world || world->typeID != kFormType_TESWorldSpace)
                return false;
            void*& physics = g_made[space];
            if (!physics)
            {
                uint32_t before = FreeMb();
                alignas(16) float centre[4] = {around.x * 4096.0f + 2048, around.y * 4096.0f + 2048, 0, 0};
                physics = reinterpret_cast<void*(__cdecl*)(const float*)>(layout::kCreateHavokWorld)(centre);
                CheckHavokHeap("a second physics world made");
                LOG_INFO("Second world: a physics world made for %08X round cell %d, %d (%s; address space free %u MB, "
                    "was %u)", space, around.x, around.y, physics ? "done" : "FAILED", FreeMb(), before);
                if (!physics)
                    return false;
            }
            g_physics = physics;
            g_world = world;
            g_steps = 0;
            g_stepMs = g_stepMostMs = 0;
            LOG_INFO("Second world: %s (%08X) runs here for a friend from now (address space free: %u MB)",
                WorldName(space).c_str(), space, FreeMb());
            return true;
        }

        void Stop(const char* why, bool unload)
        {
            if (!g_world)
                return;
            uint32_t space = WorldId(), before = FreeMb();
            size_t cells = g_cells.size();
            while (!g_cells.empty())
                Detach(coop::Cell(g_cells.begin()->first), g_cells.begin()->second, unload);
            g_world = nullptr;   // after the detaching: it takes the bodies out of their physics world
            g_physics = nullptr;
            LOG_INFO("Second world: %s (%08X) let go, %zu cells: %s (its physics took %.2f ms a frame, %.1f at most; address "
                "space free %u MB, was %u)", WorldName(space).c_str(), space, cells, why,
                g_steps ? g_stepMs / g_steps : 0.0, g_stepMostMs, FreeMb(), before);
        }
    }

    bool InstallSecondWorldGuard()
    {
        if (g_cellPhysicsNext)
            return true;
        const uint8_t start[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xFC};
        HookStart(layout::kCellHavokWorld, start, sizeof(start),
            reinterpret_cast<const void*>(&CellPhysicsHook), g_cellPhysicsNext);
        if (g_cellPhysicsNext)
            LOG_INFO("Second world: a friend's outdoor world can have its own physics (hooked GetbhkWorld)");
        else
            LOG_ERROR("Second world: the game's GetbhkWorld isn't as expected; no second outdoor world is run");
        return g_cellPhysicsNext != nullptr;
    }

    bool IsOtherWorld(uint32_t space, int steps)
    {
        return OtherWorldAt(space, steps) && space != OutdoorWorldId();
    }

    bool SecondWorldRuns() { return g_world != nullptr; }
    bool IsSecondWorld(uint32_t space) { return space && space == WorldId(); }
    uint32_t SecondWorldChanged() { return g_changed; }

    bool InSecondWorld(uint32_t space, float x, float y)
    {
        return IsSecondWorld(space) && g_cells.count({CellOf(x), CellOf(y)});
    }

    bool IsSecondWorldCell(const TESObjectCELL* cell)
    {
        void* world = g_world;
        return world && cell && At<void*>(cell, layout::kCellWorldSpace) == world;
    }

    bool InSecondWorldCell(const TESObjectREFR* ref) { return ref && IsSecondWorldCell(ref->parentCell); }

    bool SecondWorldHoldsScript(const TESObjectREFR* ref)
    {
        if (!ref || !g_world.load())
            return false;
        for (uint32_t id : kHeldScripts)
            if (ref->refID == id && InSecondWorldCell(ref))
            {
                static std::atomic<uint32_t> s_last{0};
                if (s_last.exchange(id) != id)
                    LOG_INFO("Second world: the script of %08X, which acts on our player, is held back there", id);
                return true;
            }
        return false;
    }

    std::vector<const TESObjectCELL*> SecondWorldCells()
    {
        std::vector<const TESObjectCELL*> out;
        for (const auto& [at, cell] : g_cells)
            if (StateOf(cell) == 6)
                out.push_back(static_cast<const TESObjectCELL*>(cell));
        return out;
    }

    void LetGoOfSecondWorld(const char* why)
    {
        Stop(why, true);
        g_rule.Forget();
        UnloadLeftover();
    }

    bool ForgetSecondWorldCell(void* cell, const char* how)
    {
        g_leftover.erase(std::remove(g_leftover.begin(), g_leftover.end(), cell), g_leftover.end());
        for (auto it = g_cells.begin(); it != g_cells.end(); ++it)
            if (it->second == cell)
            {
                LOG_WARN("Second world: cell %d, %d: the game %s it (state %d); not ours any more", it->first.first,
                    it->first.second, how, StateOf(cell));
                g_cells.erase(it);
                ++g_changed;
                return true;
            }
        return false;
    }

    void EnteringWorld(void* world)
    {
        if (!world || world != g_world)
            return;
        // the grid is being filled: nothing is unloaded now, it may be the cell the game is about to use
        Stop("our player goes there; detached before the game attaches it", false);
        g_rule.Forget();
    }

#ifdef NVCOOP_LAB
    namespace
    {
        // the bodies and characters of the second world's cells, and the physics world each is in
        std::string LookAtBodies()
        {
            if (!g_physics)
                return "";
            std::vector<void*> nodes;
            for (auto& [at, cell] : g_cells)
                if (void* node = reinterpret_cast<void*(__thiscall*)(void*)>(layout::kCellNode)(cell))
                    nodes.push_back(node);
            std::vector<TESObjectREFR*> all, there;
            NearbyActors(all);
            for (TESObjectREFR* a : all)
                if (InSecondWorldCell(a))
                    there.push_back(a);
            return CheckPhysicsWorlds(g_physics, nodes, there);
        }
    }
#endif

    void StepSecondWorld()
    {
        void* physics = g_physics;
#ifdef NVCOOP_LAB
        CheckHavokHeap("between two frames of ours");
        NameSweep(physics, "the second world");
        NameSweep(reinterpret_cast<void*(__cdecl*)()>(layout::kOutdoorHavokWorld)(), "the outdoor world");
        static uint32_t s_nextBodies = 0;
        if (uint32_t now = GetTickCount(); physics && static_cast<int32_t>(now - s_nextBodies) >= 0)
        {
            s_nextBodies = now + 500;
            LookAtBodies();
        }
        if (static bool s_said = false; physics && !s_said && AiThreadsRunning())
        {
            s_said = true;
            LOG_WARN("Second world: the game's AI threads are running while its physics are stepped");
        }
#endif
        if (!physics || g_cells.empty())
            return;
        auto value = [](uintptr_t at) { return *reinterpret_cast<const float*>(at); };
        if (float marker = value(layout::kPhysicsMarker), step = value(layout::kPhysicsStep), speed = value(layout::kWorldSpeed);
            !coop::PhysicsStepFits(marker, step, speed))
        {
            if (static bool s_said = false; marker > 0 && !s_said)
            {
                s_said = true;
                LOG_INFO("Second world: its physics wait a frame, the world's speed has just changed (%.4f to go in steps of "
                    "%.6f)", marker, step * speed);
            }
            return;
        }
        LARGE_INTEGER from, to, rate;
        QueryPerformanceFrequency(&rate);
        QueryPerformanceCounter(&from);
        // both worlds get their share of waiting bodies each frame, not only the first
        auto& added = *reinterpret_cast<uint8_t*>(layout::kPhysicsAdded);
        const uint8_t before = std::exchange(added, uint8_t{0});
        reinterpret_cast<bool(__thiscall*)(void*)>(layout::kStepHavokWorld)(physics);
        added = before;
        QueryPerformanceCounter(&to);
        double ms = (to.QuadPart - from.QuadPart) * 1000.0 / rate.QuadPart;
        CheckHavokHeap("the second world's physics stepped");
        ++g_steps;
        g_stepMs += ms;
        g_stepMostMs = ms > g_stepMostMs ? ms : g_stepMostMs;
        for (auto& [at, cell] : g_cells)
            Hide(cell);
    }

    bool UpdateSecondWorld(bool hosting, const std::vector<coop::FriendAway>& friends, const coop::FarMemory& memory,
        bool othersShort, uint32_t now)
    {
        static bool s_refused = false;
        hosting = hosting && g_cellPhysicsNext;
        // each frame: our player may have changed worlds without the grid being filled (into an interior there)
        if (g_world && (!hosting || WorldId() == OutdoorWorldId()))
        {
            Stop(hosting ? "our player is there now" : "not hosting, or switched off", hosting ? false : true);
            g_rule.Forget();
        }
        if (static_cast<int32_t>(now - g_nextLook) < 0)
            return !s_refused;
        g_nextLook = now + 500;
        UnloadLeftover();
        s_refused = false;
        if (!hosting)
            return true;

        if (static_cast<int32_t>(now - g_nextCare) >= 0)
        {
            g_nextCare = now + 1000;
            for (auto& [at, cell] : std::map<coop::Cell, void*>(g_cells))
                if (!g_cells.count(at))
                    continue;
                else if (int state = StateOf(cell); state != 6)
                {
                    LOG_WARN("Second world: cell %d, %d isn't attached any more (state %d); forgotten", at.first,
                        at.second, state);
                    g_cells.erase(at);
                    ++g_changed;
                }
                else
                {
                    AttachCellLights(cell, false);   // a reference whose 3D loads later adds its light then
                    if (TakeCellOutOfBuffer(cell))
                        LOG_WARN("Second world: cell %d, %d was in the cell buffer; taken out", at.first, at.second);
                }
        }

        coop::OtherWorldRule::Plan plan = g_rule.Look(friends, OutdoorWorldId(), memory, othersShort, now);
        s_refused = plan.memoryFull;
        if (plan.space != WorldId())
        {
            Stop(plan.why, true);
            if (!plan.space)
                return !s_refused;
            const coop::FriendAway* first = nullptr;
            for (const coop::FriendAway& f : friends)
                if (f.space == plan.space && (!first || f.id < first->id))
                    first = &f;
            if (!first || !Start(plan.space, *first))
            {
                g_rule.Forget();
                g_nextLook = now + 5000;
                return !s_refused;
            }
        }
        if (!plan.space)
            return !s_refused;

        std::vector<coop::FriendCell> there;
        for (const coop::FriendAway& f : friends)
            if (f.space == plan.space)
                there.push_back({f.id, f.x, f.y});
        if (there.empty())   // kept a while: they may only be indoors
            return !s_refused;
        std::set<coop::Cell> ours;
        for (const auto& [at, cell] : g_cells)
            ours.insert(at);
        coop::FarPlan cells = coop::PlanFarCells(ours, there, 0, 0, coop::kOtherWorld, coop::RoomForMore(memory));
        for (const coop::Cell& at : cells.detach)
            if (auto it = g_cells.find(at); it != g_cells.end())
                Detach(at, it->second, true);
        for (const coop::Cell& at : cells.attach)
        {
            NoCellLoads alone;
            if (!alone)
            {
                g_nextLook = now + 50;
                break;
            }
            std::string why;
            if (Attach(g_world, at, why))
            {
                LOG_INFO("Second world: cell %d, %d attached (%zu now; address space free %u MB)", at.first, at.second,
                    g_cells.size(), FreeMb());
                g_nextLook = now + 250;
            }
            else
            {
                LOG_WARN("Second world: cell %d, %d not attached: %s", at.first, at.second, why.c_str());
                g_nextLook = now + 5000;
            }
        }
        return !s_refused;
    }

    std::string SecondWorldText()
    {
        char one[260];
        snprintf(one, sizeof(one), "world space=%08X cells=%zu free=%u steps=%u step_ms=%.3f most_ms=%.2f", WorldId(),
            g_cells.size(), FreeMb(), g_steps, g_steps ? g_stepMs / g_steps : 0.0, g_stepMostMs);
        std::string out = one + (" " + WaterText());
#ifdef NVCOOP_LAB
        out += " " + HavokHeapText() + " " + LookAtBodies();
#endif
        std::vector<TESObjectREFR*> actors;
        NearbyActors(actors);
        for (TESObjectREFR* a : actors)
        {
            coop::Pose at;
            static std::map<uint32_t, uint32_t> s_seen;   // who was there, and in which world
            if (!GetPose(a, at))
                continue;
            if (!IsSecondWorld(at.space))
            {
                // one that left it for our player's world: a package that follows "the player"
                if (auto was = s_seen.find(RefId(a)); was != s_seen.end() && was->second != at.space && WorldId())
                {
                    snprintf(one, sizeof(one), " ; stray %08X space=%08X", RefId(a), at.space);
                    out += one;
                }
                continue;
            }
            s_seen[RefId(a)] = at.space;
            snprintf(one, sizeof(one), " ; actor %08X pos=%.0f,%.0f,%.0f ours=%d loaded=%d dead=%d combat=%d", RefId(a),
                at.x, at.y, at.z, InSecondWorld(at.space, at.x, at.y) ? 1 : 0, Is3DLoaded(a) ? 1 : 0, IsDead(a) ? 1 : 0,
                InCombat(a) ? 1 : 0);
            out += one;
        }
        return out;
    }
}
