// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/own_body.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/havok.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

// The host saw neither their gun nor, in third person, their body for a minute after a door, and nothing in the log said
// why (2026-12-23). It isn't that the models were missing from the cell: the game puts the one that shows back by itself.
namespace game
{
    namespace
    {
        constexpr uint32_t kFirstPersonNode = 0x694, kThirdPersonFlag = 0x64A, kLastSeen = 0xC8, kFade = 0xB8;
        constexpr uintptr_t kFadeFrame = 0x011F9138;   // counted up each frame; a fade node keeps the last it was drawn in
        constexpr uint32_t kLongMs = 1000;
        constexpr int kTimes = 20;   // it can be right (a scope, the camera looking up)
#ifdef NVCOOP_LAB
        bool g_hide = false;
#endif
    }

    void NoteOwnBody(uint32_t now)
    {
        static uint32_t s_since = 0;
        static bool s_gone = false, s_said = false;
        static int s_times = 0;
        TESObjectREFR* me = Player();
        char* body = me && me->renderState ? reinterpret_cast<char*>(me->renderState->niNode) : nullptr;
        char* arms = me ? *reinterpret_cast<char**>(reinterpret_cast<char*>(me) + kFirstPersonNode) : nullptr;
        if (!body || !arms || s_times >= kTimes || InMenuMode() || InLoadingScreen())
        {
            s_gone = false;
            return;
        }
        uint32_t& bodyFlags = *reinterpret_cast<uint32_t*>(body + layout::kNiFlags);
        uint32_t& armsFlags = *reinterpret_cast<uint32_t*>(arms + layout::kNiFlags);
#ifdef NVCOOP_LAB
        if (g_hide)
        {
            bodyFlags |= 1;
            armsFlags |= 1;
        }
#endif
        const bool third = reinterpret_cast<const uint8_t*>(me)[kThirdPersonFlag] != 0;
        const int unseen = *reinterpret_cast<const int*>(kFadeFrame) - *reinterpret_cast<const int*>(body + kLastSeen);
        const bool gone = third ? (bodyFlags & 1) || unseen > 20 || *reinterpret_cast<const float*>(body + kFade) < 0.1f
                                : (bodyFlags & 1) && (armsFlags & 1);
        if (gone && !s_gone)
        {
            s_since = now;
            s_said = false;
        }
        s_gone = gone;
        if (!gone || s_said || now - s_since < kLongMs)
            return;
        s_said = true;
        ++s_times;
        LOG_INFO("Our own character isn't drawn (%s person): %s", third ? "third" : "first", OwnBody().c_str());
    }

#ifdef NVCOOP_LAB
    void LabHideOwnBody(bool on) { g_hide = on; }
#endif
}
