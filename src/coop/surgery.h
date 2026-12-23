// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace coop
{
    // The surgery on Caesar: by the machine in his tent, or by hand. A friend answers its question in their own game.
    // The quest's stage or objective that follows reaches the host's game, but not what the script does beside it.
    constexpr uint32_t kSurgeryQuest = 0x001252D6;                                   // VMS35
    constexpr uint32_t kSurgeryMachineScript = 0x001252CE, kCaesarScript = 0x00137622;
    constexpr uint32_t kSurgeryMachine = 0x00162C04, kCaesar = 0x00121FF0;
    constexpr uint32_t kLucius = 0x0011FC9E, kLuciusConfronts = 0x00173233;          // what he does when Caesar dies

    enum class Surgery
    {
        None,
        Repaired,   // the machine works again
        Cured,
        Killed,
        KilledByMachine,
    };
    constexpr Surgery SurgeryOf(uint32_t script, uint32_t quest, bool stage, bool objectiveDone, uint32_t number)
    {
        if (quest != kSurgeryQuest || (script != kSurgeryMachineScript && script != kCaesarScript))
            return Surgery::None;
        bool machine = script == kSurgeryMachineScript;
        if (objectiveDone)
            return machine && number == 30 ? Surgery::Repaired : Surgery::None;
        if (!stage)
            return Surgery::None;
        if (number == (machine ? 105u : 100u))
            return Surgery::Cured;
        if (number == (machine ? 130u : 101u))
            return machine ? Surgery::KilledByMachine : Surgery::Killed;
        return Surgery::None;
    }
    // Caesar's own script asks the player who stands there: the answer is theirs, though he is the host's NPC
    constexpr bool IsSurgeryAnswer(uint32_t script, uint32_t quest, bool stage, uint32_t number)
    {
        return script == kCaesarScript && SurgeryOf(script, quest, stage, false, number) != Surgery::None;
    }
}
