// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/scene_graph.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace game
{
    namespace
    {
        template <typename T>
        T& Field(void* object, uint32_t offset)
        {
            return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(object) + offset);
        }

        void* Scene() { return reinterpret_cast<void**>(layout::kShadowSceneNodes)[0]; }
        bool g_keep = true;
        uintptr_t g_setGraphSite = 0;
        int g_holding = 0;   // our attaches running (KeepScenePortalGraph)

        // TESObjectCELL::AttachToWorld's call to ShadowSceneNode::SetPortalGraph
        void __fastcall SetGraphHook(void* scene, void*, void* graph)
        {
            if (g_holding > 0)
            {
                // the cell's graph without the change (lights dropped, the old graph's links undone); the
                // player's is put back when our attach ends
                Field<void*>(scene, layout::kScenePortalGraph) = graph;
                return;
            }
            reinterpret_cast<void(__thiscall*)(void*, void*)>(layout::kSceneSetPortalGraph)(scene, graph);
        }
    }

    bool InstallScenePortalGraphGuard()
    {
        if (g_setGraphSite)
            return true;
        // the call in AttachToWorld (which ends where TESObjectCELL::Detach starts)
        for (uintptr_t at = layout::kCellAttachStart; at + 5 <= layout::kCellDetach; ++at)
        {
            const auto* p = reinterpret_cast<const uint8_t*>(at);
            int32_t rel;
            std::memcpy(&rel, p + 1, 4);
            if (p[0] == 0xE8 && at + 5 + rel == layout::kSceneSetPortalGraph)
            {
                if (HookCall(at, reinterpret_cast<const void*>(&SetGraphHook)) != layout::kSceneSetPortalGraph)
                    break;
                g_setGraphSite = at;
                LOG_INFO("Far areas: the cell attach's portal graph change hooked (at %08X)", static_cast<unsigned>(at));
                return true;
            }
        }
        LOG_WARN("Far areas: the cell attach's portal graph change isn't as expected (another plugin?); a far cell "
            "attached for the first time may still drop the lights of our interior");
        return false;
    }

    void KeepSceneGraph(bool on) { g_keep = on; }
    bool KeepingSceneGraph() { return g_keep; }

    KeepScenePortalGraph::KeepScenePortalGraph(void* cell, const char* what) : what_(what)
    {
        scene_ = g_keep ? Scene() : nullptr;
        if (!scene_ || !cell)
            return;
        players_ = Field<void*>(scene_, layout::kScenePortalGraph);
        cells_ = Field<void*>(cell, layout::kCellPortalGraph);
        if (g_setGraphSite)
        {
            hooked_ = true;
            ++g_holding;
            return;
        }
        if (cells_ && cells_ != players_)
        {
            // straight into the field, not through SetPortalGraph: that is what drops the lights
            Field<void*>(scene_, layout::kScenePortalGraph) = cells_;
            swapped_ = true;
        }
    }

    KeepScenePortalGraph::~KeepScenePortalGraph()
    {
        if (!scene_)
            return;
        if (hooked_)
        {
            --g_holding;
            if (Field<void*>(scene_, layout::kScenePortalGraph) != players_)
            {
                Field<void*>(scene_, layout::kScenePortalGraph) = players_;
                LOG_DEBUG("%s: the scene's portal graph kept as the player's (the cell's is another)", what_);
            }
            return;
        }
        void* now = Field<void*>(scene_, layout::kScenePortalGraph);
        if (now != (swapped_ ? cells_ : players_))
            LOG_WARN("%s: the game changed the scene's portal graph while attaching (%p, ours %p, the cell's %p): "
                "the player's lights were dropped; graph put back", what_, now, players_, cells_);
        if (swapped_ || now != players_)
        {
            Field<void*>(scene_, layout::kScenePortalGraph) = players_;
            LOG_DEBUG("%s: the scene's portal graph kept as the player's (the cell's is another)", what_);
        }
    }

    void AttachCellLights(void* cell, bool attach)
    {
        if (cell && g_keep)
            reinterpret_cast<void(__thiscall*)(void*, bool)>(layout::kCellAttachLights)(cell, attach);
    }

    std::string SceneText()
    {
        void* scene = Scene();
        TESObjectREFR* player = Player();
        void* cell = player ? player->parentCell : nullptr;
        if (!scene || !cell)
            return "no scene";
        void* graph = Field<void*>(scene, layout::kScenePortalGraph);
        void* cells = Field<void*>(cell, layout::kCellPortalGraph);
        bool interior = (Field<uint8_t>(cell, layout::kCellFlags) & 1) != 0;
        char out[200];
        std::snprintf(out, sizeof(out), "scene cell=%08X interior=%d graph_is_cells=%d graph=%d cellgraph=%d "
            "lights=%u pos=%.0f,%.0f,%.0f", reinterpret_cast<TESForm*>(cell)->refID, interior ? 1 : 0,
            graph == cells ? 1 : 0, graph ? 1 : 0, cells ? 1 : 0, Field<uint32_t>(scene, layout::kSceneLightCount),
            player->posX, player->posY, player->posZ);
        return out;
    }
}
