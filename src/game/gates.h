// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

class TESObjectREFR;

namespace coop { class Coop; }

namespace game
{
    // Scenes that take every player at once (coop/both_gate.h has the rules and the list). The script that starts one
    // is held in each game until the host's game says everyone is there; then it runs in each for its own player.
    bool GateHoldsScript(const TESObjectREFR* owner);
    bool GateHoldsQuest(uint32_t script);      // a quest's own script
    bool GateHoldsUse(const TESObjectREFR* ref);   // "IsActionRef Player" is no there
    bool IsGateRef(uint32_t ref);              // one of those that start these scenes
    void UsedGate(uint32_t ref);               // our player used something
    void TalkedAtGate(const TESObjectREFR* speaker);   // our player said a line to them
    void SaidAtGate(uint32_t line);            // a friend's game: our player's line has ended
    void StoodInGate(uint32_t box, bool in);   // our player stepped into or out of a trigger box
    void UpdateGates(coop::Coop& coop, bool setting, bool down, uint32_t now);
    void ForgetGates();                        // a save loads
#ifdef NVCOOP_LAB
    std::string LabGate(const coop::Coop& coop);
    std::string LabGateButton(int button);   // presses a button of its box
#endif
}
