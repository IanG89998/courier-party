// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>

// Groups that turn on the player as a whole once one of them starts to fight him. That is a script's: "OnStartCombat
// player ... SetEnemy <group> PlayerFaction". It names the player, so it never ran for a fight against a friend, and
// the rest of the group stood by. Every player is in PlayerFaction: after it, the group fights them all.
namespace coop
{
    constexpr uint32_t kGroupTurnsScripts[] = {
        0x000DA12A,   // the Powder Gangers of the prison (26 kinds of them)
        0x0011D217, 0x0011C54C,   // Nero and Big Sal: the Omertas' bosses
        // these move a quest too, for all players: a friend who fights them causes what the host would
        0x00161897,   // the Tops: Benny's men and the Chairmen
        0x0015F5B9, 0x00156FB4, 0x00137622,   // the Fort: the legionaries, the weather station's guards, Caesar
        0x0012424B, 0x001251BE, 0x001251C6,   // the Van Graffs: Gloria, Jean-Baptiste, Simon
        0x00115CB8, 0x0010E3E2,   // Boulder City: the NCR's troopers, Jessup of the Great Khans
        0x00105D4D,   // the Powder Gangers in Goodsprings
        0x00148A36,   // the mercenaries in Jacobstown
    };
    constexpr bool GroupTurns(uint32_t script)
    {
        return std::find(std::begin(kGroupTurnsScripts), std::end(kGroupTurnsScripts), script) != std::end(kGroupTurnsScripts);
    }
}
