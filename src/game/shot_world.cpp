// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/shot_world.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <vector>

namespace game
{
    namespace
    {
        // Each asks for a cell's physics world three times: twice for the shot's own cell (is there one, how far does
        // it reach), then for our player's, and looks for a hit in that last one.
        struct Pick
        {
            const char* what;
            uintptr_t from, to;
        };
        constexpr Pick kPicks[] = {
            {"shots", 0x009C03F0, 0x009C0D80},    // Projectile::RunTargetPick
            {"flames", 0x009B36F0, 0x009B3CB0},   // FlameProjectile::RunTargetPick
        };

        using CellPhysicsFn = void*(__fastcall*)(void* cell, void*);

        thread_local void* t_shotCell = nullptr;
        bool g_installed = false;
        std::atomic<bool> g_own{true};
        std::atomic<uint32_t> g_asked{0}, g_moved{0};

        void* PhysicsOf(void* cell) { return reinterpret_cast<CellPhysicsFn>(layout::kCellHavokWorld)(cell, nullptr); }

        void* __fastcall ShotCellPhysics(void* cell, void*)
        {
            t_shotCell = cell;
            return PhysicsOf(cell);
        }

        void* __fastcall PickPhysics(void* playerCell, void*)
        {
            void* players = PhysicsOf(playerCell);
            void* own = t_shotCell ? PhysicsOf(t_shotCell) : nullptr;
            ++g_asked;
            if (!own || own == players)
                return players;
            ++g_moved;
            return g_own ? own : players;
        }

        std::vector<uintptr_t> CallsOf(const Pick& pick, uintptr_t target)
        {
            std::vector<uintptr_t> out;
            for (uintptr_t at = pick.from; at + 5 <= pick.to; ++at)
            {
                const auto* p = reinterpret_cast<const uint8_t*>(at);
                int32_t rel;
                std::memcpy(&rel, p + 1, 4);
                if (p[0] == 0xE8 && at + 5 + rel == target)
                    out.push_back(at);
            }
            return out;
        }
    }

    bool InstallShotsInTheirOwnWorld()
    {
        if (g_installed)
            return true;
        std::vector<uintptr_t> calls[std::size(kPicks)];
        for (size_t i = 0; i < std::size(kPicks); ++i)
        {
            calls[i] = CallsOf(kPicks[i], layout::kCellHavokWorld);
            if (calls[i].size() != 3)
            {
                LOG_ERROR("Shots: %zu calls instead of 3 in the game's search for what %s hit; left as it is",
                    calls[i].size(), kPicks[i].what);
                return false;
            }
        }
        for (const auto& three : calls)
        {
            HookCall(three[0], reinterpret_cast<const void*>(&ShotCellPhysics));
            HookCall(three[1], reinterpret_cast<const void*>(&ShotCellPhysics));
            HookCall(three[2], reinterpret_cast<const void*>(&PickPhysics));
        }
        return g_installed = true;
    }

#ifdef NVCOOP_LAB
    void LabOwnShots(bool own) { g_own = own; }

    std::string LabShots()
    {
        return "ownshots=" + std::to_string(g_own ? 1 : 0) + " installed=" + std::to_string(g_installed ? 1 : 0) +
            " asked=" + std::to_string(g_asked) + " elsewhere=" + std::to_string(g_moved);
    }
#endif
}
