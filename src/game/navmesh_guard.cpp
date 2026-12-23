// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/navmesh_guard.h"

#include "game/addresses.h"
#include "game/far_cells.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>
#include <map>
#include <mutex>

// A character far from the camera isn't moved by the physics: the game sets it on the navmesh, wherever that says the
// floor is (MobileObject::Move). Where it finds no navmesh it uses the physics after all, and out there the floor can be
// missing: at Hoover Dam two engineers stand on a deck that is filed in the cell next door, and fell 1700 units to their
// death when a friend came by (2026-12-22).
namespace game
{
    namespace
    {
        using HeightFn = bool(__cdecl*)(const float* at, void* cell, void* world, float* height);
        HeightFn g_height = nullptr;
        std::atomic<bool> g_on{true}, g_throw{true}, g_noMap{false}, g_edge{false};
        std::atomic<uint32_t> g_held{0}, g_letGo{0}, g_thrown{0};

        constexpr uint32_t kModelsLoad = 5000;   // ms from the last cell round someone being there to its floors being there
        constexpr float kOverLand = 100;         // the land is always there; only someone well above it needs a floor

        struct Wait { uint32_t since, asked; bool over; };
        std::mutex g_waitsLock;
        std::map<void*, Wait> g_waits;   // cells whose neighbours are all there: since when

        // Whether what someone in this cell stands on may not be loaded: a cell next door is missing, or only just came
        bool FloorMayBeMissing(void* cell, void* world, const float* at)
        {
            const uint32_t now = GetTickCount();
            const bool around = !g_edge && CellsLoadedAround(world, at[0], at[1]);
            std::lock_guard<std::mutex> lock(g_waitsLock);
            if (!around)
            {
                g_waits.erase(cell);
                return true;
            }
            if (g_waits.size() > 200)
                g_waits.clear();
            auto [it, fresh] = g_waits.try_emplace(cell, Wait{now, now, false});
            Wait& w = it->second;
            if (!fresh && now - w.asked > 1000)   // nobody asked for a while: they can have come and gone
                w = {now, now, false};
            w.asked = now;
            if (now - w.since < kModelsLoad)
                return true;
            if (!w.over)
            {
                w.over = true;
                uint32_t n = ++g_letGo;
                if (n <= 5 || n % 100 == 0)
                    LOG_INFO("AI: everything round cell %08X is loaded: people there with no navmesh are left to the physics "
                        "again (%u so far)", static_cast<TESForm*>(cell)->refID, n);
            }
            return false;
        }

        // Runs on the game's AI threads too. The game asks this only for a character far from the camera that isn't dead,
        // unconscious or knocked down: those fall as ever.
        bool __cdecl Height(const float* at, void* cell, void* world, float* height)
        {
            const bool away = world && LoadedForFriend(cell);
            if (!(g_noMap && away) && g_height(at, cell, world, height))
                return true;
            float land = 0;
            if (!g_on || !away || !reinterpret_cast<bool(__thiscall*)(void*, const float*, float*)>(layout::kCellLandHeight)(
                    cell, at, &land) || at[2] < land + kOverLand || !FloorMayBeMissing(cell, world, at))
                return false;
            *height = at[2];
            uint32_t n = ++g_held;
            if (n <= 5 || n % 10000 == 0)
                LOG_INFO("AI: someone at %.0f, %.0f, %.0f near a friend has no navmesh there and stands %.0f above the land: "
                    "kept at that height until the floor is loaded (%u so far)", at[0], at[1], at[2], at[2] - land, n);
            return true;
        }
    }

    // The navmeshes of an unloaded cell wait some seconds until the game's garbage collector gets to them. A cell loaded
    // again meanwhile went without: the loader skips each record whose form still exists (TESObjectCELL::
    // LoadTempDataFromFile), and then the old ones were thrown away. The far cells are often loaded again that soon: a
    // friend goes back and forth, and each cell let go can push another out of the game's cell buffer.
    void ThrowNavMeshesAway()
    {
        if (!g_throw)
            return;
        void* const list = reinterpret_cast<void*>(layout::kGarbageNavMeshes);
        void* const next = reinterpret_cast<void*>(layout::kGarbageNavMeshesNext);
        const auto count = [](void* of) { return reinterpret_cast<uint32_t(__thiscall*)(void*)>(layout::kNavMeshListCount)(of); };
        if (!count(list) && !count(next))
            return;
        reinterpret_cast<void(__cdecl*)(const char*, int)>(layout::kGarbageCollectorEnter)("NVCoop: a cell is loaded", 1);
        uint32_t gone = 0;
        for (int round = 0; round < 2; ++round)   // as GarbageCollector::Update does it, but all of them
        {
            for (; count(list) && gone < 5000; ++gone)
            {
                uint8_t* mesh = *reinterpret_cast<uint8_t**(__thiscall*)(void*, uint32_t)>(layout::kNavMeshListAt)(list, 0);
                reinterpret_cast<void(__thiscall*)(void*)>(layout::kReferenceDrop)(mesh + layout::kNavMeshReferences);
                reinterpret_cast<void(__thiscall*)(void*, uint32_t, int)>(layout::kNavMeshListRemove)(list, 0, 1);
            }
            if (!count(next))
                break;
            reinterpret_cast<void(__cdecl*)(void*, void*)>(layout::kNavMeshListMove)(next, list);
            reinterpret_cast<void(__thiscall*)(void*, int)>(layout::kNavMeshListClear)(next, 1);
        }
        reinterpret_cast<void(__cdecl*)(int)>(layout::kGarbageCollectorLeave)(1);
        static uint32_t s_times = 0;
        g_thrown += gone;
        if (++s_times <= 5 || s_times % 500 == 0)
            LOG_INFO("AI: %u navmeshes of unloaded cells thrown away before a cell is loaded (%u so far, %u times)", gone,
                g_thrown.load(), s_times);
    }

    void HoldPeopleUp()
    {
        if (g_height)
            return;
        if (HookCall(layout::kMoveNavMeshHeightCall, reinterpret_cast<const void*>(&Height), g_height))
            LOG_INFO("AI: people near a far friend stay up until their floor is loaded");
        else
            LOG_WARN("AI: the game's movement code at %08X isn't as expected; people near a far friend can fall through "
                "floors", static_cast<uint32_t>(layout::kMoveNavMeshHeightCall));
    }

#ifdef NVCOOP_LAB
    std::string LabHoldUp(const std::string& what)
    {
        if (what == "on" || what == "off" || what == "nomap" || what == "edge" || what == "nothrow" || what == "throwonly")
        {
            g_on = what != "off" && what != "throwonly";
            g_throw = what != "off" && what != "nothrow";
            g_noMap = what == "nomap" || what == "edge";
            g_edge = what == "edge";
        }
        else if (!what.empty())
        {
            TESObjectREFR* who = LookupRef(std::strtoul(what.c_str(), nullptr, 16));
            coop::Pose at{};
            if (!who || !GetPose(who, at))
                return "no such character";
            float place[3] = {at.x, at.y, at.z}, height = 0;
            TESObjectCELL* cell = who->parentCell;
            const bool map = cell && g_height && g_height(place, cell, cell->worldSpace, &height);
            char text[160];
            snprintf(text, sizeof(text), "at=%.0f,%.0f,%.0f dead=%d navmesh=%d around=%d", at.x, at.y, at.z, IsDead(who), map,
                cell && CellsLoadedAround(cell->worldSpace, at.x, at.y));
            return text;
        }
        return "holdup=" + std::to_string(g_on) + " held=" + std::to_string(g_held.load()) + " letgo=" +
            std::to_string(g_letGo.load()) + " thrown=" + std::to_string(g_thrown.load());
    }
#endif
}
