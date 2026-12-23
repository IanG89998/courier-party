// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    // The picture comes back after Windows took the graphics device away (device_back.cpp)
    void InstallDeviceBack();
    // The texture DirectX is asked for now will be made again after such a loss, so it may be in video memory only
    bool TextureComesBack();
#ifdef NVCOOP_LAB
    std::string LabDeviceBack();
#endif
}
