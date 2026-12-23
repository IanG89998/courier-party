// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
#pragma once

#include <string>

// Cells of ours detached with their 3D built, which the player's grid may take next: built_cells.cpp
namespace game
{
    bool InstallBuiltCells();
    void NoteBuiltCell(void* cell);     // detached by us, its 3D built, and not in the game's cell buffer
    void ForgetBuiltCell(void* cell);   // the game unloads or frees it
    std::string OcclusionPlanesText();  // for tests: the planes the outdoor scene lists, those listed again and those freed
    void LabBuiltCells(bool on);        // false: as the game does it
}
