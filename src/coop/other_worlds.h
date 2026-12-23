// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace coop
{
    // The outdoor worlds the host's game may run for a friend while the host is elsewhere (game/second_world.cpp).
    // Left out: Lucky38World (its script moves the player), the test and scene worlds no friend walks in, and WastelandNV,
    // which the far cells look after. step: 1 for Freeside and the Strip, 2 for
    // the others that need nothing more, 3 for those with scenes that move the player for good (the final battle, a story's
    // turning points and ways out), which take both players
    struct OtherWorld
    {
        std::string_view file;
        uint32_t id;   // without the plugin's place in the load order
        const char* name;
        int step;
    };

    inline constexpr OtherWorld kOtherWorlds[] = {
        {"FalloutNV.esm", 0x10BEEA, "Freeside", 1},
        {"FalloutNV.esm", 0x13B308, "the Strip", 1},
        {"FalloutNV.esm", 0x12D94D, "north Freeside", 2},
        {"FalloutNV.esm", 0x12D94E, "the Old Mormon Fort", 2},
        {"FalloutNV.esm", 0x13C0B6, "the Fort", 3},
        {"FalloutNV.esm", 0x110628, "the Gomorrah courtyard", 2},
        {"FalloutNV.esm", 0x14C723, "Boulder City", 2},
        {"FalloutNV.esm", 0x148C05, "Camp McCarran, Westside and North Vegas", 2},   // WastelandNVmini
        {"FalloutNV.esm", 0x12A914, "the Sharecropper Farms' greenhouses", 2},
        {"DeadMoney.esm", 0x000BAC, "the Villa", 3},
        {"DeadMoney.esm", 0x001315, "the Villa's north west", 3},
        {"DeadMoney.esm", 0x003575, "the Villa's south east", 3},
        {"DeadMoney.esm", 0x006EDB, "the Villa's south west", 3},
        {"DeadMoney.esm", 0x0076BA, "the Villa, Dean's part", 3},
        {"DeadMoney.esm", 0x0094E8, "the Villa, Christine's part", 3},
        {"DeadMoney.esm", 0x00B050, "the Villa's north east", 3},
        {"HonestHearts.esm", 0x00683B, "Zion", 3},
        {"OldWorldBlues.esm", 0x000E81, "the Big Empty", 2},
        {"OldWorldBlues.esm", 0x00C6FA, "Higgs Village", 2},
        {"LonesomeRoad.esm", 0x002866, "Hopeville's road", 3},
        {"LonesomeRoad.esm", 0x002C7E, "the Divide", 3},
        {"LonesomeRoad.esm", 0x002F73, "the High Road", 3},
        {"LonesomeRoad.esm", 0x004D5D, "the Divide's overlook", 3},
        {"LonesomeRoad.esm", 0x00A9ED, "the Long 15", 3},
        {"LonesomeRoad.esm", 0x00AA01, "Dry Wells", 3},
        {"LonesomeRoad.esm", 0x00AA02, "the second silo", 3},
    };

    inline constexpr int kOtherWorldSteps = 3;   // all of them

    // the entry for a worldspace, null for one that isn't run. steps: 0 none, up to 3 (SecondOutdoorArea)
    inline const OtherWorld* FindOtherWorld(uint32_t space, const std::vector<std::string>& loadOrder, int steps)
    {
        const size_t index = space >> 24;
        if (!space || index >= loadOrder.size())
            return nullptr;
        auto same = [](std::string_view a, std::string_view b) {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                auto low = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
                if (low(a[i]) != low(b[i]))
                    return false;
            }
            return true;
        };
        for (const OtherWorld& w : kOtherWorlds)
            if (w.step <= steps && w.id == (space & 0xFFFFFF) && same(w.file, loadOrder[index]))
                return &w;
        return nullptr;
    }
}
