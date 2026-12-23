// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace game
{
    // Areas around far friends: who and what is there stays there when our player changes cell (area_warp.cpp)
    void KeepFriendsPlacesFromWarp();
#ifdef NVCOOP_LAB
    void LabAreaWarp(bool keep);   // false: as the game does it
#endif
}
