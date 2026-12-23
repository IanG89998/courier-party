// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // Hooks the graph change in TESObjectCELL::AttachToWorld: while one of ours is held, the attached cell's graph
    // is stored without dropping lights (a cell attached for the first time gets its graph in there, after the
    // check below could read it). Without the hook, the graph is only kept when the cell had one already.
    bool InstallScenePortalGraphGuard();

    // The game's scene (ShadowSceneNode 0) renders through one portal graph, the player's cell's. Attaching a cell
    // (TESObjectCELL::AttachToWorld) makes that cell's graph the scene's, and ShadowSceneNode::SetPortalGraph drops
    // every light whenever the graph changes. The game only attaches the cell the player goes into, so that is
    // right for it. When we attach a cell the player isn't in (a far cell, a far interior) with the player in
    // another graph, the player's interior lost its lights and its rooms were culled by the other cell's graph:
    // "lighting doesn't work, some chunks don't load" (2026-12-21). Held around our attach, this keeps the scene's
    // graph and lights the player's: the scene already holds the attached cell's graph while it runs, so the game
    // sees no change and drops nothing, and the player's graph is put back after it.
    class KeepScenePortalGraph
    {
    public:
        KeepScenePortalGraph(void* cell, const char* what);
        ~KeepScenePortalGraph();
        KeepScenePortalGraph(const KeepScenePortalGraph&) = delete;
        KeepScenePortalGraph& operator=(const KeepScenePortalGraph&) = delete;

    private:
        void* scene_ = nullptr;
        void* players_ = nullptr;
        void* cells_ = nullptr;
        bool swapped_ = false;
        bool hooked_ = false;
        const char* what_;
    };

    // tests: off attaches as the mod did before (the game's graph change, the far interior's lights on)
    void KeepSceneGraph(bool on);
    bool KeepingSceneGraph();

    // The lights of a cell we attached hidden (a far interior): out of the scene, or back in
    void AttachCellLights(void* cell, bool attach);

    // tests: the scene's portal graph and lights against our player's cell ("labstate scene")
    std::string SceneText();
}
