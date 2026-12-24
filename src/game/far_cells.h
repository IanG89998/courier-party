// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "coop/far_area.h"

class TESObjectREFR;

namespace game
{
    int FarCellState(int x, int y);
    bool AttachFarCell(int x, int y, std::string& why);
    bool DetachFarCell(int x, int y, std::string& why);
    bool IsGridCell(int x, int y);
    bool IsOutdoorCellLoaded(uint32_t world, float x, float y);   // attached, with everything in it
    std::string GridState();   // for the lab: the middle cell of our loaded cells, how far they reach, and our own cell
    // for an outdoor cell of any world: our own attach, with that cell's physics world (far cells, second_world.cpp)
    // While one lives, an object's script doesn't run its GameMode block. As the game attaches a cell it runs the scripts
    // of what is in it, once: what they do on being loaded is for the friend there too, but a GameMode block takes our
    // player to be there. Vulpes was moved "to the player" into the casino they were still in, once and for good, and
    // his offer was lost (2026-12-23). These blocks run when our player comes.
    struct PlayerElsewhere
    {
        PlayerElsewhere();
        ~PlayerElsewhere();
    private:
        unsigned long m_before;
    };
    bool AttachOutdoorCell(void* cell, int x, int y, void* physics, const char* who, std::string& why);
    void* OutdoorCell(void* world, int x, int y, bool create);
    bool IsGridCell(void* cell);
    bool TakeCellOutOfBuffer(void* cell);
    std::string WaterText();   // for tests: the placed water the game lists, with entries that have no 3D or are listed again
    void UpdateFarCells(uint32_t now);
    bool InstallFarCellGuard();
    bool KeepFarCellsIndoors(bool keep);
    bool LoadFarLand(bool load);
    std::string FarCellRefs(int x, int y);
    std::string TesPlace();
    void LetGoOfFarCells();
    // false: a cell a friend needs was refused, our game being short of memory
    bool UpdateFarArea(bool hosting, const std::vector<coop::FriendCell>& friends, coop::Room room, uint32_t now);
    // Unloads one cell the game keeps in case the player comes back; never one of its grid. False: none to unload
    bool FreeUnusedCell();
    // Unloads the models, or the textures, that the game keeps though nothing uses them. False: not possible here
    enum class Unused { Models, Textures };
    bool FreeUnused(Unused what);
    // The same for models, a part a frame: the models a few at a time (about budgetMs), then what the game does with them.
    // It leaves out what took longest and gives no address space back: its lists of things to delete (the game empties
    // them a little every frame) and its pools of small blocks. Not possible here: all in one part.
    struct ModelPart
    {
        bool done = false, more = false;   // done false: nothing could be unloaded
        const char* what = "";
        double ms = 0, jobMs = 0;          // the whole part, and its job alone
    };
    ModelPart FreeModelsPart(double budgetMs);
    bool InFarCell(float x, float y);
    // An outdoor cell that isn't there for our own player: we are indoors, or it's outside their grid
    bool LoadedForFriend(void* cell);
    // The outdoor cell at that place and the eight round it are all there. Only looks; the AI threads ask too
    bool CellsLoadedAround(void* world, float x, float y);
    // tests: a far cell the game itself unloads stops being ours at once (on), or as before (off)
    bool ForgetUnloadedCells(bool forget);
    // tests: the game's cell buffer never pushes out a cell of the player's grid (on), or as before (off)
    bool GuardCellBuffer(bool guard);
    std::string CellBufferText();
    // tests: the far ground kept right when the physics area moves (on), or as the game leaves it
    bool KeepFarGround(bool keep);
    // tests: rays cast down on the land of each far cell and under each NPC there: does the ground hold?
    std::string LabLandProbe(uint32_t layer);
    // not for players' characters (their refs): standins.cpp puts each where its player is
    void KeepFarActorsInPlace(bool farPlaces, const std::vector<uint32_t>& characters);
    // tests: an actor put back keeps no fall height from beside the host (on), or lands with it as before
    bool KeepFallHeight(bool keep);
#ifdef NVCOOP_LAB
    // tests: that actor's fall height, state and health in the log whenever one changes (0: off)
    void TraceFallOf(uint32_t ref);
#endif
    uint32_t OutdoorWorldId();
    bool InRunPlace(uint32_t space, float x, float y);
    // It stands where our game only runs because a friend is there. The game runs the scripts of people there, but no
    // object's own: TES::RunScripts goes through our player's room, or the cells around them
    bool InFriendsPlace(const TESObjectREFR* ref);
}
