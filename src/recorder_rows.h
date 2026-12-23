// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

// What the recorder (coop/recorder.h) is told about the game, a little each frame.
const std::string& RecorderFolder();
void RecordRows(uint32_t now);
void RecordMemory();   // walks the whole address space: not on the game's thread
