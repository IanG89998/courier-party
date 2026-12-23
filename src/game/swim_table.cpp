// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/swim_table.h"

#include "game/addresses.h"
#include "log.h"

#include <windows.h>

#include <cstring>
#include <vector>

// Where a swimming actor is (MobileObject::GetPos) comes back in one of five places the game takes in turn: it adds one
// to a count, and only then sets a count of five back to nothing. The main thread and both AI threads do so with no
// lock. When one adds while another is between those two steps, a position goes past the last place, over the lock of
// the lip sync queue (FalloutNV.exe+DDF7E0), and the next NPC to say something on an AI thread waits for that lock for
// good, and the game with it. Seen at Hoover Dam, a friend at the river and the host elsewhere, in 3 of 3 runs. The
// places are ours now, with room to spare; nothing else uses them.
namespace game
{
    namespace
    {
        constexpr uint32_t kUses = 6;
        constexpr uint32_t kTheirs = 5;
        constexpr uint32_t kOurs = 64;
        constexpr float kUntouched = -1.0e30f;

        float g_places[kOurs][3];
        uint32_t g_overruns = 0;
        bool g_ours = false;
    }

    void GuardSwimTable()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        for (uint32_t i = kTheirs; i < kOurs; ++i)
            g_places[i][0] = kUntouched;

        // each place in the function that names the table: its start, or one of the three numbers of a position
        auto* code = reinterpret_cast<uint8_t*>(addr::kSwimmerPos);
        std::vector<uint8_t*> sites;
        for (uint32_t i = 0; i + 4 <= addr::kSwimmerPosSize; ++i)
        {
            uint32_t value;
            std::memcpy(&value, code + i, 4);
            if (value >= addr::kSwimTable && value < addr::kSwimTable + 12 && (value - addr::kSwimTable) % 4 == 0)
                sites.push_back(code + i);
        }
        if (sites.size() != kUses)
        {
            LOG_WARN("AI: the game's code for a swimmer's place isn't as expected (%zu uses of its table, not %u); left "
                "alone, so the game can still freeze near water", sites.size(), kUses);
            return;
        }
        DWORD old;
        VirtualProtect(code, addr::kSwimmerPosSize, PAGE_EXECUTE_READWRITE, &old);
        for (uint8_t* site : sites)
        {
            uint32_t value;
            std::memcpy(&value, site, 4);
            value = value - addr::kSwimTable + reinterpret_cast<uint32_t>(&g_places[0][0]);
            std::memcpy(site, &value, 4);
        }
        VirtualProtect(code, addr::kSwimmerPosSize, old, &old);
        FlushInstructionCache(GetCurrentProcess(), code, addr::kSwimmerPosSize);
        g_ours = true;
        LOG_INFO("AI: swimmers' places are kept in a table with room to spare (%zu uses)", sites.size());
    }

    uint32_t SwimTableOverruns()
    {
        for (uint32_t i = kTheirs; g_ours && i < kOurs; ++i)
            if (g_places[i][0] != kUntouched)
            {
                g_places[i][0] = kUntouched;
                if (++g_overruns <= 20)
                    LOG_INFO("AI: a swimmer's place went past the game's own table (%u times now); it would have broken "
                        "a lock, and the game could have stopped for good", g_overruns);
            }
        return g_overruns;
    }
}
