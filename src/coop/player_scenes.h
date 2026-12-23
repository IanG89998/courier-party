// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace coop
{
    // Scripts that take, or give back, what "the player" carries, and whose player that is. All FalloutNV.esm's.
    enum class SceneOf : uint8_t
    {
        Everyone,      // not one of these
        OwnGame,       // each game's script stops its own player: done in that game, for nobody else
        SpeakerHere,   // whoever said the line that starts it, and only where that player is: their own game
        Speaker,       // whoever said the line; the script runs in the host's game alone
    };
    constexpr uint32_t kMcCarranRoomIn = 0x000FB4DD, kMcCarranRoomOut = 0x000FB4DE, kMcCarranRoomLocker = 0x00172434;
    constexpr uint32_t kHiddenValleyEscort = 0x0015E57A, kBennyDuel = 0x00136A24;

    // Sent out with the collar, the player is held until this door's script has the intercom talk to them: its greeting
    // lets go of them.
    constexpr uint32_t kIntercomDoor = 0x000E3665;

    constexpr SceneOf SceneOfScript(uint32_t script)
    {
        switch (script)
        {
        case kMcCarranRoomIn:
        case kMcCarranRoomOut: return SceneOf::OwnGame;
        case kHiddenValleyEscort: return SceneOf::SpeakerHere;
        case kBennyDuel: return SceneOf::Speaker;
        }
        return SceneOf::Everyone;
    }

    // The script that a line starts by naming this trigger or quest in its own script; 0: none of these.
    constexpr uint32_t SceneStartedBy(uint32_t form)
    {
        switch (form)
        {
        case 0x000A46CC: return kHiddenValleyEscort;   // the box in which Ramos takes them to the Elder
        case 0x0017A972: return kBennyDuel;            // the timer's quest between Benny's last word and the pit
        }
        return 0;
    }
}
