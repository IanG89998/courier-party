// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "dev/floor_watch.h"

#ifdef NVCOOP_LAB

#include "game/addresses.h"
#include "game/far_interior.h"
#include "game/game.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"
#include "nvse/GameProcess.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

namespace dev
{
    namespace
    {
        namespace layout = game::layout;
        constexpr uint32_t kWatchMs = 8000;
        constexpr float kUp = 40, kDown = 300, kSunk = 60;
        constexpr uint32_t kLayer = 6;   // as "landprobe"

        struct Seen
        {
            float x = 0, y = 0, z = 0;      // where the person was in the first look
            int body = -1, state = -1, loaded = -1, floor = -1, spot = -1, sunk = -1, level = -2;
            int firstBody = -1, firstFloor = -1, firstSunk = -1, frames = 0, bare = 0;
            bool spotAtSunk = false;
        };
        struct Room { uint32_t since = 0; int frames = 0; bool done = false; std::map<uint32_t, Seen> people; };

        bool g_on = false;
        uint32_t g_holdMs = 0;
        struct Held { uint32_t cell; char* world; std::vector<char*> bodies; bool told = false; };
        std::map<uint32_t, Held> g_held;
        int g_heldBodies = 0;

        template <typename T>
        T& At(char* object, uint32_t offset) { return *reinterpret_cast<T*>(object + offset); }
        constexpr uintptr_t kAddReference = 0x00C90510, kRemoveReference = 0x00C905B0, kAddEntity = 0x00C914D0, kRemoveEntity = 0x00C91620;
        constexpr uint32_t kOwnFixedBody = 0x24;   // hkpWorld's own, for constraints

        // as if their models weren't loaded yet
        void TakeOut(Held& h)
        {
            char* island = At<char*>(h.world, layout::kHkWorldFixedIsland);
            char* const* bodies = At<char* const*>(island, layout::kHkIslandBodies);
            const int count = At<int>(island, layout::kHkIslandBodies + 4);
            std::vector<char*> out;
            for (int i = 0; bodies && i < count; ++i)
                if (bodies[i] && bodies[i] != At<char*>(h.world, kOwnFixedBody))
                    out.push_back(bodies[i]);
            for (char* body : out)
            {
                bool gone;
                reinterpret_cast<void(__thiscall*)(char*)>(kAddReference)(body);
                reinterpret_cast<void(__thiscall*)(char*, bool*, char*)>(kRemoveEntity)(h.world, &gone, body);
                h.bodies.push_back(body);
            }
        }

        void PutBack(Held& h, bool there)
        {
            for (char* body : h.bodies)
            {
                // more than ours: its object is still there
                if (there && !At<char*>(body, layout::kHkWorldObjectWorld) && At<uint16_t>(body, 6) > 1)
                    reinterpret_cast<void*(__thiscall*)(char*, char*, int)>(kAddEntity)(h.world, body, 0);
                reinterpret_cast<void(__thiscall*)(char*)>(kRemoveReference)(body);
            }
            LOG_INFO("Floors %08X: %zu still bodies %s (test)", h.cell, h.bodies.size(), there ? "back in its physics" : "let go of");
            g_heldBodies += static_cast<int>(h.bodies.size());
            h.bodies.clear();
        }
        std::map<uint32_t, Room> g_rooms;
        int g_attaches = 0, g_people = 0, g_bare = 0, g_sunk = 0;

        // the height a ray straight down meets in this physics world
        bool Down(void* world, float x, float y, float z, float& hit)
        {
            alignas(16) uint8_t pick[0xB0] = {};
            auto* f = reinterpret_cast<float*>(pick);
            f[0] = f[4] = x / 7.0f;
            f[1] = f[5] = y / 7.0f;
            f[2] = (z + kUp) / 7.0f;
            f[6] = (z - kDown) / 7.0f;
            *reinterpret_cast<uint32_t*>(pick + 0x24) = kLayer;
            *reinterpret_cast<float*>(pick + 0x40) = 1.0f;
            *reinterpret_cast<int32_t*>(pick + 0x44) = -1;
            *reinterpret_cast<int32_t*>(pick + 0x50) = -1;
            __try
            {
                reinterpret_cast<bool(__thiscall*)(void*, void*)>(layout::kHavokPick)(world, pick);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            const float part = *reinterpret_cast<float*>(pick + 0x40);
            hit = z + kUp - (kUp + kDown) * part;
            return part >= 0 && part < 1;
        }

        void* WorldOf(const TESObjectCELL* cell)
        {
            return reinterpret_cast<void*(__thiscall*)(const void*)>(layout::kCellHavokWorld)(cell);
        }

        // 0: no body in the physics; else its state (0 on the ground, 1 jumping, 2 in the air) in `state`
        int Body(TESObjectREFR* a, int& state)
        {
            __try
            {
                void* c = reinterpret_cast<void*(__thiscall*)(TESObjectREFR*)>(layout::kGetCharController)(a);
                state = c ? reinterpret_cast<int(__fastcall*)(void*)>(layout::kControllerState)(c) : -1;
                return c != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                state = -1;
                return 0;
            }
        }

        void Look(uint32_t id, Room& room, TESObjectREFR* a, void* world, int ms)
        {
            const uint32_t ref = a->refID;
            const bool first = !room.people.count(ref);
            Seen& s = room.people[ref];
            if (first)
                s.x = a->posX, s.y = a->posY, s.z = a->posZ;
            BaseProcess* process = static_cast<Actor*>(a)->baseProcess;
            int state = -1;
            float under = 0, there = 0;
            const int body = Body(a, state), loaded = game::Is3DLoaded(a), level = process ? static_cast<int>(process->processLevel) : -1;
            const int floor = world && Down(world, a->posX, a->posY, a->posZ, under);
            const int spot = world && Down(world, s.x, s.y, s.z, there);
            const int sunk = s.z - a->posZ > kSunk;
            ++s.frames;
            s.bare += body && !floor;
            if (body && s.firstBody < 0)
                s.firstBody = ms;
            if (spot && s.firstFloor < 0)
                s.firstFloor = ms;
            if (sunk && s.firstSunk < 0)
                s.firstSunk = ms, s.spotAtSunk = spot != 0;
            if (body == s.body && state == s.state && loaded == s.loaded && floor == s.floor && spot == s.spot && sunk == s.sunk &&
                level == s.level)
                return;
            s.body = body, s.state = state, s.loaded = loaded, s.floor = floor, s.spot = spot, s.sunk = sunk, s.level = level;
            LOG_INFO("Floors %08X +%d ms frame %d: %s (%08X)%s at %.0f, %.0f, %.0f: 3D %d, body %d, state %d, process %d; floor under "
                "them %s (%.0f), where they began %s (%.0f)%s", id, ms, room.frames, game::Name(a), ref, game::IsDead(a) ? ", dead" : "",
                a->posX, a->posY, a->posZ, loaded, body, state, level, floor ? "there" : "MISSING", floor ? under - a->posZ : 0.0f,
                spot ? "there" : "MISSING", spot ? there - s.z : 0.0f, sunk ? ", SUNK" : "");
        }

        void Sum(uint32_t id, Room& room)
        {
            int bare = 0, sunk = 0;
            for (const auto& [ref, s] : room.people)
            {
                bare += s.bare != 0;
                sunk += s.firstSunk >= 0;
                if (s.bare || s.firstSunk >= 0)
                    LOG_INFO("Floors %08X: %08X: body from +%d ms, floor at their spot from +%d ms, sunk from +%d ms (floor at their "
                        "spot then: %d), %d of %d frames with a body and no floor", id, ref, s.firstBody, s.firstFloor, s.firstSunk,
                        s.spotAtSunk, s.bare, s.frames);
            }
            LOG_INFO("Floors %08X: %d people in %d frames, %d had a body without a floor, %d sank", id,
                static_cast<int>(room.people.size()), room.frames, bare, sunk);
            ++g_attaches;
            g_people += static_cast<int>(room.people.size());
            g_bare += bare;
            g_sunk += sunk;
            room.done = true;
            room.people.clear();
        }
    }

    void WatchFloors(bool on)
    {
        g_on = on;
        g_rooms.clear();
        g_attaches = g_people = g_bare = g_sunk = 0;
    }

    void HoldFloors(uint32_t ms) { g_holdMs = ms; }

    void LookAtFloors(uint32_t now)
    {
        if (!game::AiThreadsRunning())
        {
            for (auto it = g_held.begin(); it != g_held.end();)
            {
                if (game::IsFarInterior(it->first))
                {
                    ++it;
                    continue;
                }
                PutBack(it->second, false);
                it = g_held.erase(it);
            }
            for (const TESObjectCELL* cell : game::FarInteriorCells())
            {
                char* physics = static_cast<char*>(WorldOf(cell));
                char* havok = physics ? At<char*>(physics, layout::kHavokObject) : nullptr;
                if (!havok || (!g_holdMs && !g_held.count(cell->refID)))
                    continue;
                Held& h = g_held[cell->refID];
                h.cell = cell->refID;
                h.world = havok;
                if (game::FarInteriorAge(cell) < static_cast<int64_t>(g_holdMs))
                    TakeOut(h);
                else if (!h.told)
                    h.told = true, PutBack(h, true);
            }
        }
        if (!g_on)
            return;
        for (auto it = g_rooms.begin(); it != g_rooms.end();)
        {
            if (game::IsFarInterior(it->first))
            {
                ++it;
                continue;
            }
            if (!it->second.done)
                Sum(it->first, it->second);
            it = g_rooms.erase(it);
        }
        for (const TESObjectCELL* cell : game::FarInteriorCells())
        {
            Room& room = g_rooms[cell->refID];
            if (room.done)
                continue;
            if (!room.frames)
                room.since = now;
            const int ms = static_cast<int>(now - room.since);
            bool hidden = false;
            std::vector<uint32_t> actors;
            game::FarInteriorState(cell->refID, hidden, actors);
            void* world = WorldOf(cell);
            for (uint32_t id : actors)
                if (TESObjectREFR* a = game::LookupRef(id); a && !(a->flags & (layout::kRefDeleted | layout::kRefDisabled)))
                    Look(cell->refID, room, a, world, ms);
            ++room.frames;
            if (ms > static_cast<int>(kWatchMs))
                Sum(cell->refID, room);
        }
    }

    std::string FloorsText()
    {
        char out[160];
        std::snprintf(out, sizeof(out), "floors on=%d attaches=%d people=%d bare=%d heldbodies=%d sunk=%d", g_on, g_attaches, g_people, g_bare,
            g_heldBodies, g_sunk);
        return out;
    }
}

#endif
