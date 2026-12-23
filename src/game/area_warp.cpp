// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/area_warp.h"

#include "game/addresses.h"
#include "game/far_cells.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

// The game keeps everything that moves inside the area loaded around the player (LoadedAreaBound). When the player
// changes cell, it sets every actor and loose body outside the new area down beside the player. With areas around far
// friends that is everyone near the friend, at each of our player's travels. KeepFarActorsInPlace (far_cells.cpp) put
// the actors back a frame later, which was too late for the dead: the game sets each limb of a body down on the same
// spot, so the body burst, was torn between the two places and fell through the land. The living began to fall beside
// the host. So in a friend's place those two functions are left out. Runs on the main thread, from Main::OnIdle.
namespace game
{
    namespace
    {
        using WarpActorFn = void(__thiscall*)(void* bound, TESObjectREFR* actor);
        using WarpBodyFn = void(__thiscall*)(void* bound, void* body, void* moved);
        WarpActorFn g_warpActor = nullptr;   // the game's own
        WarpBodyFn g_warpBody = nullptr;
        bool g_keep = true;
        uint32_t g_actors = 0, g_bodies = 0, g_saidAt = 0;

        // once a frame for a body at the area's edge, so not a line for each
        void Say()
        {
            uint32_t now = GetTickCount();
            if (g_saidAt && now - g_saidAt < 10000)
                return;
            g_saidAt = now ? now : 1;
            LOG_INFO("Far cells: the game wanted to set those near a far friend down next to us; they stay (%u times for "
                "actors, %u for bodies so far)", g_actors, g_bodies);
        }

        void __fastcall WarpActor(void* bound, void*, TESObjectREFR* actor)
        {
            if (!g_keep || !InFriendsPlace(actor))
                return g_warpActor(bound, actor);
            ++g_actors;
            Say();
        }

        bool Calls(uintptr_t site, uintptr_t function)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const void*>(site + 1), 4);
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == function;
        }

        bool BodyInFriendsPlace(const void* body)
        {
            const char* havok = body ? *reinterpret_cast<const char* const*>(static_cast<const char*>(body) + layout::kHavokObject)
                                     : nullptr;
            if (!havok)
                return false;
            auto* ref = reinterpret_cast<TESObjectREFR*(__cdecl*)(const void*)>(layout::kFindCollidableRef)(
                havok + layout::kHkBodyCollidable);
            if (ref)
                return InFriendsPlace(ref);
            const auto* at = reinterpret_cast<const float*>(havok + layout::kHkBodyPosition);
            return InRunPlace(OutdoorWorldId(), at[0] * 7.0f, at[1] * 7.0f);
        }

        void __fastcall WarpBody(void* bound, void*, void* body, void* moved)
        {
            if (!g_keep || !BodyInFriendsPlace(body))
                return g_warpBody(bound, body, moved);
            ++g_bodies;
            Say();
        }
    }

    void KeepFriendsPlacesFromWarp()
    {
        int found = 0;
        for (uintptr_t site : layout::kWarpActorCalls)
            found += Calls(site, layout::kWarpActor) &&
                HookCall(site, reinterpret_cast<const void*>(&WarpActor), g_warpActor);
        for (uintptr_t site : layout::kWarpBodyCalls)
            found += Calls(site, layout::kWarpBody) &&
                HookCall(site, reinterpret_cast<const void*>(&WarpBody), g_warpBody);
        if (found == 4)
            LOG_INFO("Far cells: those near a far friend stay there when our player changes cell");
        else
            LOG_WARN("Far cells: %d of the 4 places where the game sets others down next to us are as expected", found);
    }

#ifdef NVCOOP_LAB
    void LabAreaWarp(bool keep) { g_keep = keep; }
#endif
}
