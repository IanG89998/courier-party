// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/screen.h"
#include "coop/clock.h"
#include "game/internal.h"

#include <algorithm>
#include <cmath>

namespace game
{
    ScreenLook ReadScreen()
    {
        static const void* s_effectVtbl = nullptr;   // an effect made from a form: the sky's four are such
        ScreenLook out;
        const char* tes = *reinterpret_cast<const char* const*>(layout::kTesSingleton);
        const char* sky = *reinterpret_cast<const char* const*>(addr::kSkySingleton);
        if (!tes || !sky)
            return out;
        auto id = [](const TESForm* form) { return form ? form->refID : 0; };
        out.weather = id(At<const TESForm*>(sky, 0x10));
        out.forced = id(At<const TESForm*>(sky, 0x1C));
        const void* ofSky[4];
        for (int i = 0; i < 4; ++i)
            if ((ofSky[i] = At<const void*>(sky, layout::kSkyImageSpaces + 4 * i)) != nullptr)
                s_effectVtbl = At<const void*>(ofSky[i], 0);
        if (!s_effectVtbl)
            return out;
        int n = 0;
        for (const char* node = tes + layout::kTesImageSpaces; node && n < 200; node = At<const char*>(node, 4), ++n)
        {
            const void* effect = At<const void*>(node, 0);
            if (!effect || At<const void*>(effect, 0) != s_effectVtbl || At<uint8_t>(effect, 8) ||
                std::find(ofSky, ofSky + 4, effect) != ofSky + 4)
                continue;
            if (uint32_t form = id(At<const TESForm*>(effect, 0x1C)))
                out.effects.push_back(form);
        }
        std::sort(out.effects.begin(), out.effects.end());
        out.effects.erase(std::unique(out.effects.begin(), out.effects.end()), out.effects.end());
        return out;
    }

    void UpdateScreen(coop::Coop& coop, uint32_t now)
    {
        constexpr uint32_t kEveryMs = 5000;
        constexpr float kTogether = 2500;   // further apart, one may be in a storm the other hasn't reached
        static uint32_t s_next = 0;
        if (!coop.InGame() || !coop::IsDue(now, s_next))
            return;
        s_next = now + kEveryMs;
        if (coop.GetRole() == coop::Role::Host)
        {
            ScreenLook mine = ReadScreen();
            return coop.SendScreen({mine.forced, std::move(mine.effects)});
        }
        const net::HostScreen* host = coop.HostScreenNow(now);
        auto player = coop.Remotes().find(0);
        coop::Pose me, there;
        if (!host || player == coop.Remotes().end() || !player->second.motion.Sample(now, there) || !GetPose(Player(), me) ||
            me.space != there.space || std::hypot(me.x - there.x, me.y - there.y) > kTogether)
            return;
        ScreenLook mine = ReadScreen();
        for (const coop::Disagreement& d : coop::CompareScreens(mine.forced, mine.effects, host->forced, host->effects))
            coop.SawDesync(d);
    }

#ifdef NVCOOP_LAB
    std::string LabScreen()
    {
        const char* tes = *reinterpret_cast<const char* const*>(layout::kTesSingleton);
        const char* sky = *reinterpret_cast<const char* const*>(addr::kSkySingleton);
        if (!tes || !sky)
            return "no sky";
        auto id = [](const TESForm* form) { return form ? form->refID : 0; };
        const void* formVtbl = nullptr;
        const void* ofSky[4];
        for (int i = 0; i < 4; ++i)
        {
            ofSky[i] = At<const void*>(sky, layout::kSkyImageSpaces + 4 * i);
            if (ofSky[i])
                formVtbl = At<const void*>(ofSky[i], 0);
        }
        char one[256];
        std::snprintf(one, sizeof(one), "sky all weather=%08X last=%08X default=%08X override=%08X hour=%.3f "
            "updated=%.3f pct=%.3f mode=%u flags=%X", id(At<const TESForm*>(sky, 0x10)),
            id(At<const TESForm*>(sky, 0x14)), id(At<const TESForm*>(sky, 0x18)), id(At<const TESForm*>(sky, 0x1C)),
            At<float>(sky, 0xEC), At<float>(sky, 0xF0), At<float>(sky, 0xF4), At<uint32_t>(sky, 0xF8),
            At<uint32_t>(sky, 0x118));
        std::string out = one;
        out += " ; raw all";
        for (int at = 0x24; at < 0x11C; at += 4)
        {
            std::snprintf(one, sizeof(one), " x%02X=%.4g", at, At<float>(sky, at));
            out += one;
        }
        int n = 0;
        for (const char* node = tes + layout::kTesImageSpaces; node && n < 200; node = At<const char*>(node, 4))
        {
            const void* effect = At<const void*>(node, 0);
            if (!effect)
                continue;
            int slot = -1;
            for (int i = 0; i < 4; ++i)
                if (ofSky[i] == effect)
                    slot = i;
            bool form = formVtbl && At<const void*>(effect, 0) == formVtbl;
            std::snprintf(one, sizeof(one), " ; effect %d of=%08X was=%08X weather=%d strength=%.3f start=%.1f flags=%X "
                "sky=%d at=%p kind=%p", n++, form ? id(At<const TESForm*>(effect, 0x1C)) : 0,
                form ? id(At<const TESForm*>(effect, 0x20)) : 0, At<uint8_t>(effect, 8), At<float>(effect, 0xC),
                At<float>(effect, 0x14), At<uint32_t>(effect, 0x18), slot, effect, At<const void*>(effect, 0));
            out += one;
        }
        return out;
    }
#endif
}
