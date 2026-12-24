// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    // Someone in another outdoor world or interior than our player isn't lifted onto the ground our player's world has there
    void KeepToTheirOwnGround();
    // whom MobileObject::Move is moving on this thread, or null
    TESObjectREFR* MoverHere();
#ifdef NVCOOP_LAB
    // on, off (as the game does it), or "" to ask; who would have been lifted, how often and how far
    std::string LabOwnGround(const std::string& what);
#endif
}
