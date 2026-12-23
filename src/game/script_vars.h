// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <string>
#include <vector>

class TESForm;
class TESObjectREFR;

namespace game
{
    // The variables of a quest's script, or of a reference's; a global's value, as its variable 0. A variable that names something made while playing is
    // left out: the friend's game has another ID for it.
    void ReadScriptVars(const TESForm* questRefOrGlobal, std::vector<net::ScriptVar>& out);
    void ReadQuestScriptVars(bool (*accept)(uint32_t quest, const void* context), const void* context,
        std::vector<net::ScriptVar>& out);
    // The variable's name in the script ("": none kept)
    std::string ScriptVarName(const TESForm* questOrRef, uint32_t var);
    // the clinic's variables about implants, from our own player's perks (coop/implants.h); true when any changed
    bool SetOwnImplants();
    // false: no such variable here
    bool WriteScriptVar(TESForm* questRefOrGlobal, uint32_t var, uint64_t bits);

    // The references whose variables a dialogue line's script may set: those it names, and the speaker.
    std::vector<TESObjectREFR*> RefsOfLine(void* info, bool onEnd, TESObjectREFR* speaker);
    // The items and notes a dialogue line's script names, with how many our player has.
    std::vector<net::HeldItem> HeldForLine(void* info, bool onEnd);
}
