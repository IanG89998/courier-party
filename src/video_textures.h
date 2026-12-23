// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/video_room.h"

#include <string>

// The game asks DirectX to keep a copy of every texture in the game's own memory, to restore them after the graphics
// device is lost. With this they are in video memory only, which leaves more of the game's 4 GB for far areas. Same idea
// as New Vegas Tick Fix's bUseDefaultPoolForTextures (carxt); written for this mod, no code taken.
namespace video_textures
{
    void Install(coop::VideoTextures setting, bool borderless);
    void PretendCard(unsigned mb);   // tests: a graphics card this small (0: the real one)
    std::string Describe();
}
