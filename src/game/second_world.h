// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/far_area.h"

#include <cstdint>
#include <string>
#include <vector>

class TESObjectREFR;
class TESObjectCELL;

namespace game
{
    // An outdoor world the host isn't in (Freeside, the Strip), run by the host's game around a friend who is there.
    // The game has one physics world for everything outdoors, and these worlds lie at the same coordinates as the
    // middle of the Mojave: their cells get a physics world of their own, stepped here once a frame.
    bool InstallSecondWorldGuard();   // before the first save loads; false: the game's code isn't as expected
    // othersShort: a far cell or interior was refused for want of memory. False: refused for want of memory itself
    bool UpdateSecondWorld(bool hosting, const std::vector<coop::FriendAway>& friends, const coop::FarMemory& memory,
        bool othersShort, uint32_t now);
    void StepSecondWorld();
    void LetGoOfSecondWorld(const char* why);
    // the game is filling its grid with this world's cells: ours of it are detached first
    void EnteringWorld(void* world);
    // the game unloads or frees this cell (hooked in far_cells.cpp), before anything of it is gone. True: it was one of ours
    bool ForgetSecondWorldCell(void* cell, const char* how);

    bool IsOtherWorld(uint32_t space, int steps = 3);    // one we may run for a friend: not our player's own
    bool SecondWorldRuns();
    bool InSecondWorld(uint32_t space, float x, float y);
    bool IsSecondWorldCell(const TESObjectCELL* cell);
    bool InSecondWorldCell(const TESObjectREFR* ref);
    bool IsSecondWorld(uint32_t space);
    // Its script acts on "the player", who for the host's game is in another world: it would pull our player there, or
    // use up a scene nobody sees. It doesn't run while the second world does (nor in any other place: nothing changes)
    bool SecondWorldHoldsScript(const TESObjectREFR* ref);
    std::vector<const TESObjectCELL*> SecondWorldCells();
    uint32_t SecondWorldChanged();        // goes up when a cell comes or goes
    std::string SecondWorldText();        // tests
}
