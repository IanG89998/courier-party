// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/mark_files.h"

#include <cstdint>
#include <string>
#include <vector>

// Starts, stops and watches NVCoopVideo.exe, which records the game's window for the marks (coop/video.h). Off unless
// this PC's player turned it on.
void UpdateVideo(uint32_t now);      // every frame
void VideoGameCrashed();             // from the crash handler: only sets a flag the recorder looks at
void EndVideo(bool waitForPiece);    // the game is closing
void ForgetVideoPieces();            // off the game's thread: what an earlier game left and no mark needs

// Off the game's thread. Puts the finished pieces of a mark's time into its folder; false when the last one isn't
// finished yet, so it's worth another look a few seconds after the mark's end. `said`: why there's no video.
bool KeepMarkVideo(const std::string& folder, const coop::MarkInfo& info, std::string& said);
std::vector<std::string> TakeVideoNotices();
std::string LabVideo(const std::string& what);
