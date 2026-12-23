// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace dev
{
#ifdef NVCOOP_LAB
    // What has saved data is loaded in two steps: BGSSaveLoadGame::LoadForm reads the values (what points to something is
    // still its form ID then), InitForms makes pointers of the IDs. Told here: what is used between the two, and NPCs that
    // stayed there.
    void WatchHalfLoaded();
    void CheckHalfLoaded(const char* when);   // on the main thread; "frame": only what waits for a second frame
    std::string HalfLoadedText();
#endif
}
