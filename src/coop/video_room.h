// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace coop
{
    // VideoTextures in NVCoop.ini. Auto: only in this mod's borderless window
    enum class VideoTextures { Auto, Off, On };

    // A game that has the whole screen loses what is in video memory on alt-tab, and can't get it back. windowed is
    // what the graphics device says: the game may be in full screen though a window was asked for.
    inline bool KeepInVideoMemory(VideoTextures setting, bool borderless, bool windowed)
    {
        return setting == VideoTextures::On || (setting == VideoTextures::Auto && borderless && windowed);
    }

    constexpr uint32_t kVideoLeastMb = 256;    // less than this left on the graphics card: textures as the game has them
    constexpr uint32_t kVideoAgainMb = 512;

    // Is there room on the graphics card? Its memory is shared with other programs, so what we may use changes.
    class VideoRoom
    {
    public:
        bool Look(uint32_t mayUseMb, uint32_t usedMb)
        {
            uint32_t left = mayUseMb > usedMb ? mayUseMb - usedMb : 0;
            m_room = left >= (m_room ? kVideoLeastMb : kVideoAgainMb);
            return m_room;
        }

    private:
        bool m_room = true;
    };
}
