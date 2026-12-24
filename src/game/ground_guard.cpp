// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/ground_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

// After each step of a character the game looks whether they are below the land, and lifts them onto it (MobileObject::
// Move). It takes the land from the world our player is in: in the original game nobody moves anywhere else. Someone
// on the Strip, which we run for a friend, was lifted 6200 units onto the Mojave's ground at the same coordinates, and
// fell through the Strip's floor from up there when our player went indoors (Mister Holdout, 2026-12-23).
namespace game
{
    namespace
    {
        using BodyFn = void*(__thiscall*)(void* object);
        using LandFn = bool(__thiscall*)(void* tes, const float* at, float* height);
        BodyFn g_body = nullptr;
        LandFn g_land = nullptr;
        std::atomic<bool> g_on{true};
        std::atomic<uint32_t> g_kept{0};
        thread_local TESObjectREFR* t_mover = nullptr;   // whom Move is moving on this thread; it runs on the AI threads too

#ifdef NVCOOP_LAB
        struct Lift { uint32_t times; float most; };
        std::mutex g_liftsLock;
        std::map<uint32_t, Lift> g_lifts;

        void NoteLift(uint32_t ref, float by)
        {
            std::lock_guard<std::mutex> lock(g_liftsLock);
            Lift& l = g_lifts[ref];
            ++l.times;
            l.most = by > l.most ? by : l.most;
        }
#endif

        void* __fastcall Body(void* object, void*)
        {
            t_mover = static_cast<TESObjectREFR*>(object);   // Move's first question about them
            return g_body(object);
        }

        int CellOfUnits(float v) { return static_cast<int>(std::floor(v / 4096.0f)); }

        bool __fastcall Land(void* tes, void*, const float* at, float* height)
        {
            TESObjectREFR* who = t_mover;
            TESObjectCELL* cell = who ? who->parentCell : nullptr;
            // An interior has no world. The game asks only while our player is outdoors.
            if (!cell || !tes || cell->worldSpace == *reinterpret_cast<TESWorldSpace**>(static_cast<uint8_t*>(tes) +
                    layout::kTesWorldSpace))
                return g_land(tes, at, height);
#ifdef NVCOOP_LAB
            float ours = 0;
            if (g_land(tes, at, &ours) && ours - at[2] > 100)
                NoteLift(who->refID, ours - at[2]);
#endif
            if (!g_on)
                return g_land(tes, at, height);
            *height = at[2];   // the game compares it whatever we return: level with them, so no lift
            if (!cell->worldSpace)
                return false;
            float own = 0;
            if (CellOfUnits(at[0]) != CellOfUnits(who->posX) || CellOfUnits(at[1]) != CellOfUnits(who->posY) ||
                !reinterpret_cast<bool(__thiscall*)(void*, const float*, float*)>(layout::kCellLandHeight)(cell, at, &own))
                return false;
            *height = own;
            if (++g_kept == 1)
                LOG_INFO("Ground: people in an area we run for a friend are measured against its own ground");
            return true;
        }

        // The calls of a function within Move: the first one, and how many
        uintptr_t CallInMove(uintptr_t callee, int& found)
        {
            uintptr_t first = 0;
            found = 0;
            for (uintptr_t at = layout::kMobileMove; at < layout::kGetCharController - 5; ++at)
            {
                int32_t rel;
                std::memcpy(&rel, reinterpret_cast<const uint8_t*>(at) + 1, 4);
                if (*reinterpret_cast<const uint8_t*>(at) != 0xE8 || at + 5 + rel != callee)
                    continue;
                first = first ? first : at;
                ++found;
            }
            return first;
        }
    }

    TESObjectREFR* MoverHere() { return t_mover; }

    void KeepToTheirOwnGround()
    {
        if (g_land)
            return;
        int bodies = 0, lands = 0;
        const uintptr_t body = CallInMove(layout::kGetCharController, bodies), land = CallInMove(layout::kTesLandHeight, lands);
        if (body && lands == 1 && body < land && HookCall(body, reinterpret_cast<const void*>(&Body), g_body) &&
            HookCall(land, reinterpret_cast<const void*>(&Land), g_land))
            return LOG_INFO("Ground: people in another area than our player keep to its own ground (%08X, %08X)",
                static_cast<uint32_t>(body), static_cast<uint32_t>(land));
        LOG_WARN("Ground: the game's movement code isn't as expected (%d and %d calls); people in an area we run for a "
            "friend can be lifted onto the ground of ours", bodies, lands);
    }

#ifdef NVCOOP_LAB
    std::string LabOwnGround(const std::string& what)
    {
        std::lock_guard<std::mutex> lock(g_liftsLock);
        if (what == "on" || what == "off")
        {
            g_on = what == "on";
            g_lifts.clear();
        }
        std::string out = std::string("ground on=") + (g_on ? "1" : "0") + " hooked=" + (g_land ? "1" : "0") + " kept=" +
            std::to_string(g_kept.load());
        for (const auto& [ref, l] : g_lifts)
        {
            char one[80];
            snprintf(one, sizeof(one), " ; lift %08X times=%u most=%.0f", ref, l.times, l.most);
            out += one;
        }
        return out;
    }
#endif
}
