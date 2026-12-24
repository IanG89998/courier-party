// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "coop/far_area.h"

class TESObjectCELL;

namespace game
{
    bool AttachFarInterior(uint32_t cellId, std::string& why);
    bool DetachFarInterior(uint32_t cellId, std::string& why);
    int FarInteriorState(uint32_t cellId, bool& hidden, std::vector<uint32_t>& actors);
    bool ShowFarInterior(uint32_t cellId, bool show);
    void LetGoOfFarInteriors();
    void ForgetFarInterior(void* cell, const char* how);   // the game unloads or frees it
    bool IsInteriorPlace(uint32_t space);
    bool IsFarInterior(uint32_t space);
    std::vector<const TESObjectCELL*> FarInteriorCells();
    uint32_t FarInteriorsChanged();
    // any thread: ms since we attached this cell for a friend, or -1 if it isn't one of ours
    int64_t FarInteriorAge(const void* cell);
    // cellsRefused: a far cell was refused for memory; false: an interior a friend is in was
    bool UpdateFarInteriors(bool hosting, const std::vector<coop::FriendPlace>& friends, coop::Room room, uint32_t now,
        bool cellsRefused);
#ifdef NVCOOP_LAB
    void LabInteriorBuffer(bool on);   // off: an interior of ours stays in the game's buffer, as before 2026-12-23
    void LabFarInteriorWait(uint32_t ms);   // the host's game starts running a friend's interior this much later
#endif
    bool InstallFarInteriorGuard();
    bool InstallEnterGuard();
    std::string FootstepStats();
}
