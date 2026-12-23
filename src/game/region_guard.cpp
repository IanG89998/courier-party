// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/region_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstring>

// As an imposter (a distant stand-in object that shows in some regions only) loads, the game asks whether it belongs to
// a region the player is in. With no list of those regions it asks the player's cell for its own, without checking that
// there is a cell, and crashes (FalloutNV.exe+25FDA; the host was being moved to another cell, 2026-12-22). With no cell
// the answer is now "no region": the imposter starts hidden.
namespace game
{
    namespace
    {
        using RegionsFn = void*(__thiscall*)(void* cell, bool create);
        RegionsFn g_regions = nullptr;   // the game's own
        std::atomic<uint32_t> g_without{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_noCell{false};
#endif

        void* __fastcall CellRegions(void* cell, void*, bool create)
        {
#ifdef NVCOOP_LAB
            if (g_noCell.exchange(false))
                cell = nullptr;
            if (g_off)
                return g_regions(cell, create);
#endif
            if (cell)
                return g_regions(cell, create);
            uint32_t n = ++g_without;
            if (n <= 5 || n % 1000 == 0)
                LOG_WARN("Regions: an object loaded while the player had no cell; it starts hidden (the game would have "
                    "crashed; %u so far)", n);
            return nullptr;
        }
    }

    void GuardRegionsWithoutCell()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        // the one call of TESObjectCELL::GetRegionList in that function
        uintptr_t site = 0;
        int found = 0;
        for (uintptr_t at = addr::kImposterInRegion; at < addr::kImposterInRegion + 0x60; ++at)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(at) + 1, 4);
            if (*reinterpret_cast<const uint8_t*>(at) == 0xE8 && at + 5 + rel == addr::kCellRegionList)
            {
                site = at;
                ++found;
            }
        }
        g_regions = reinterpret_cast<RegionsFn>(addr::kCellRegionList);
        if (found == 1 && HookCall(site, reinterpret_cast<const void*>(&CellRegions)))
            return LOG_INFO("Regions: an object that loads while the player has no cell no longer crashes the game (%08X)",
                static_cast<uint32_t>(site));
        g_regions = nullptr;
        LOG_WARN("Regions: the game's code at %08X isn't as expected (%d calls); left alone, so an object that loads while "
            "the player has no cell can still crash the game", static_cast<uint32_t>(addr::kImposterInRegion), found);
    }

#ifdef NVCOOP_LAB
    void LabRegionGuard(bool on) { g_off = !on; }

    std::string LabRegionWithoutCell()
    {
        if (!g_regions || !Player())
            return "not hooked, or no player";
        g_noCell = true;
        bool in = reinterpret_cast<bool(__cdecl*)(void*)>(addr::kImposterInRegion)(Player());
        bool reached = !g_noCell.exchange(false);
        return std::string(reached ? "asked without a cell" : "never got to the cell") + ", in a region: " +
            (in ? "yes" : "no");
    }

    std::string LabRegions()
    {
        return "regionguard=" + std::to_string(g_regions && !g_off) + " without=" + std::to_string(g_without.load());
    }
#endif
}
