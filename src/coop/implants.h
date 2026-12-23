// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <array>
#include <cstdint>

namespace coop
{
    // The New Vegas Medical Clinic's quest remembers which implants "the player" bought, how many, and whether that is
    // as many as their Endurance allows. Every player has their own, and each player's perks already say which: so each
    // game works these variables out from its own player, and they are never shared.
    constexpr uint32_t kClinicQuest = 0x001474CB;
    constexpr uint32_t kImplantCountVar = 13, kImplantLimitVar = 14;

    struct Implant { uint32_t perk, var; };
    constexpr std::array<Implant, 9> kImplants = {{
        {0x0014C069, 2},    // Strength
        {0x0014C12D, 3},    // Perception
        {0x0014C12E, 4},    // Endurance
        {0x0014C130, 5},    // Charisma
        {0x0014C132, 6},    // Intelligence
        {0x0014C12A, 7},    // Agility
        {0x0014C134, 8},    // Luck
        {0x0014CCDF, 11},   // sub-dermal armor
        {0x0014CCE1, 12},   // monocyte breeder
    }};

    constexpr bool IsOwnImplantVar(uint32_t form, uint32_t var)
    {
        if (form != kClinicQuest)
            return false;
        bool own = var == kImplantCountVar || var == kImplantLimitVar;
        for (const Implant& i : kImplants)
            own = own || i.var == var;
        return own;
    }

    struct ImplantState { int count = 0; bool full = false; };
    constexpr ImplantState CountImplants(const std::array<bool, kImplants.size()>& has, int endurance)
    {
        ImplantState s;
        for (bool h : has)
            s.count += h ? 1 : 0;
        s.full = s.count >= endurance;
        return s;
    }
}
