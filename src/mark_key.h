// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

// The "mark this" key (coop/marks.h has the rules, coop/mark_files.h the files).
void StartMarkKey();
void UpdateMarks();        // every frame, whatever the game is doing
void FinishMarks();        // the game is closing: write what is running now
uint16_t MarkToNote();     // the mark a line typed now goes with, 0 for none
void NoteMark(const std::string& text);
void SkipMarkNote();
void LabMark(uint32_t inMs);   // press it from a test, `inMs` from now
std::string LabMarks();
