// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/talk_end.h"

#include "coop/call_scan.h"
#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstdint>

// When a voice line ends, the game puts a talking object (a talking activator, as Dead Money's holograms at the
// fountain) back to rest: MobileObject::ChangeDialogueAnimation looks for the animations of its model. When the player
// has left the place in the middle of the line the model is unloaded, and the game looks in it all the same (+65C571,
// 2026-12-22). Without a model there is no animation to end, which is an answer the game handles.
namespace game
{
    namespace
    {
        using GetController = void*(__thiscall*)(void* model, const void* kind);

        std::atomic<uint32_t> g_gone{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        bool g_hooked = false;
#endif

        void* __fastcall ModelAnimations(void* model, void*, const void* kind)
        {
            if (!model)
            {
                ++g_gone;
#ifdef NVCOOP_LAB
                if (!g_off)
#endif
                    return nullptr;
            }
            return reinterpret_cast<GetController>(addr::kGetController)(model, kind);
        }
    }

    void FixTalkEnd()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        long at = coop::FindOnlyCall(reinterpret_cast<const uint8_t*>(addr::kTalkAnimation), addr::kTalkAnimationLook,
            addr::kTalkAnimation, addr::kGetController);
        if (at < 0 || !HookCall(addr::kTalkAnimation + at, reinterpret_cast<const void*>(&ModelAnimations)))
            return LOG_WARN("Talks: the game's code isn't as expected at %08X; left alone, so leaving a talking object in "
                "the middle of its line can still crash the game", static_cast<uint32_t>(addr::kTalkAnimation));
#ifdef NVCOOP_LAB
        g_hooked = true;
#endif
        LOG_INFO("Talks: a talking object may be gone when its line ends (%08X)",
            static_cast<uint32_t>(addr::kTalkAnimation + at));
    }

#ifdef NVCOOP_LAB
    void LabTalkEnd(bool fixed) { g_off = !fixed; }

    std::string LabTalkEnds()
    {
        return "talkend=" + std::to_string(g_hooked && !g_off ? 1 : 0) + " gone=" + std::to_string(g_gone.load());
    }
#endif
}
