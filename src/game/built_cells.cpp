// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/built_cells.h"

#include "game/addresses.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>

// When the game attaches a cell, TESObjectCELL::AttachModels asks whether the cell is in the cell buffer. One that is
// has its 3D built already, and only what is missing is made. For any other, every reference is attached from the start.
// The far cells that our player's grid takes over are detached by us with their 3D built and stay out of the buffer
// (LetGo in far_cells.cpp says why), so everything in them was attached twice. The game takes a reference off its lists
// once when the cell is unloaded. What was listed twice stayed listed and pointed at freed memory: an occlusion plane
// there crashed the host on the first frame after it travelled away (+833887), or the game wrote into memory that
// belonged to something else by then (2026-12-23). So for those cells the answer is yes.
namespace game
{
    namespace
    {
        template <typename T>
        T Field(const void* object, uint32_t offset)
        {
            return *reinterpret_cast<const T*>(reinterpret_cast<const uint8_t*>(object) + offset);
        }

        using IsBufferedFn = bool(__thiscall*)(void* tes, void* cell);
        IsBufferedFn g_isBuffered = nullptr;   // the game's own
        std::set<void*> g_built;
        bool g_on = true;
        uint32_t g_times = 0;

        struct Planes
        {
            int listed = 0, twice = 0, freed = 0;
        };

        bool IsPlane(void* plane)
        {
            __try
            {
                return Field<uint32_t>(plane, 0) == layout::kVtblOcclusionPlane;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        Planes CountPlanes(void* graph)
        {
            Planes n;
            __try
            {
                void* first = Field<void*>(graph, layout::kPortalGraphOccluders);
                for (void* node = first; node && n.listed < 4000; node = Field<void*>(node, 0), ++n.listed)
                {
                    void* plane = Field<void*>(node, 8);
                    for (void* e = first; e && e != node; e = Field<void*>(e, 0))
                        if (Field<void*>(e, 8) == plane)
                        {
                            ++n.twice;
                            break;
                        }
                    if (plane && !IsPlane(plane))
                        ++n.freed;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                n.listed = -1;
            }
            return n;
        }

        bool __fastcall IsBuffered(void* tes, void*, void* cell)
        {
            const bool built = g_built.erase(cell) != 0;
            if (g_isBuffered(tes, cell))
                return true;
            if (!built || !g_on)
                return false;
            if (++g_times == 1 || g_times % 100 == 0)
                LOG_INFO("Far cells: a cell of ours goes to the player's grid with its 3D as it is, not attached a second "
                    "time (%u times)", g_times);
            return true;
        }
    }

    bool InstallBuiltCells()
    {
        if (g_isBuffered)
            return true;
        const uintptr_t at = layout::kCellAttachModelsBufferedCall;
        int32_t rel;
        std::memcpy(&rel, reinterpret_cast<const void*>(at + 1), 4);
        if (*reinterpret_cast<const uint8_t*>(at) != 0xE8 || at + 5 + rel != layout::kTesIsBuffered ||
            !HookCall(at, reinterpret_cast<const void*>(&IsBuffered), g_isBuffered))
        {
            LOG_WARN("Far cells: the game's question whether a cell is buffered isn't as expected (another plugin?); far "
                "cells our grid takes over are attached twice");
            return false;
        }
        return true;
    }

    void NoteBuiltCell(void* cell)
    {
        if (cell && g_isBuffered)
            g_built.insert(cell);
    }

    void ForgetBuiltCell(void* cell) { g_built.erase(cell); }
    void LabBuiltCells(bool on) { g_on = on; }

    std::string OcclusionPlanesText()
    {
        TESObjectREFR* player = Player();
        void* graph = player && player->parentCell ? Field<void*>(player->parentCell, layout::kCellPortalGraph) : nullptr;
        if (!graph)
            return "planes none";
        Planes n = CountPlanes(graph);
        char out[120];
        std::snprintf(out, sizeof(out), "planes listed=%d twice=%d freed=%d kept_built=%u", n.listed, n.twice, n.freed, g_times);
        return out;
    }
}
