// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // A texture file the game loads twice no longer leaves a freed entry in its table of textures (texture_table.cpp)
    void FixTextureTable();

#ifdef NVCOOP_LAB
    void LabTextureTable(bool fixed);   // false: as the game does it
    std::string LabTextureTableText();  // counts files listed twice and entries left behind; takes the table's lock
#endif
}
