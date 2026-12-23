// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <map>

namespace coop
{
    // A doctor's cures act on "player": the player of the game that runs them. They are stages of these two quests (10
    // health and limbs, 20 addictions, 30 radiation) or, with a few doctors, commands in the doctor's own script.
    constexpr uint32_t kDoctorsQuest = 0x000CE959, kOldDoctorsQuest = 0x000963D4;
    // the New Vegas Medical Clinic's fade and held controls, started by the line that was paid for
    constexpr uint32_t kClinicTimerQuest = 0x00176ACB, kClinicTimerScript = 0x00176ACA;

    constexpr bool IsCureQuest(uint32_t quest) { return quest == kDoctorsQuest || quest == kOldDoctorsQuest; }
    constexpr bool IsTreatmentQuest(uint32_t quest) { return IsCureQuest(quest) || quest == kClinicTimerQuest; }

    // what a cure may restore, by the game's number for it
    constexpr const char* CurableValue(int32_t value)
    {
        switch (value)
        {
        case 16: return "Health";
        case 25: return "PerceptionCondition";
        case 26: return "EnduranceCondition";
        case 27: return "LeftAttackCondition";
        case 28: return "RightAttackCondition";
        case 29: return "LeftMobilityCondition";
        case 30: return "RightMobilityCondition";
        case 54: return "RadiationRads";
        }
        return nullptr;
    }

    // The host's game: whose treatment it is. It goes on for seconds after the line that was paid for, in a script
    // that says only "player": the last one to speak with that doctor.
    class DoctorPatients
    {
    public:
        static constexpr uint8_t kHost = 0xFF;   // ours, or nobody's

        void Said(uint32_t npc, uint32_t script, uint8_t player)
        {
            for (uint32_t id : {npc, script})
                if (id && player == kHost)
                    m_patients.erase(id);
                else if (id)
                    m_patients[id] = player;
        }
        // by the doctor, or by the script where the command names only "player"
        uint8_t PatientOf(uint32_t npcOrScript) const
        {
            auto it = m_patients.find(npcOrScript);
            return it == m_patients.end() ? kHost : it->second;
        }
        void Clear() { m_patients.clear(); }

    private:
        std::map<uint32_t, uint8_t> m_patients;
    };
}
