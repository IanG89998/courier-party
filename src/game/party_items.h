// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <vector>

class TESForm;

namespace coop
{
    class Coop;
}

namespace game
{
    // Quest items and notes stay in the inventory of whoever got them, but count for the party in conversations: a
    // line's condition or script that asks for one finds it with any player, and one that takes it takes it from
    // whoever has it, once.
    bool WatchPartyItems();
    void UpdatePartyItems(coop::Coop& coop, uint32_t now);
    bool HasNote(const TESForm* note);

    // Around a friend's line the host's game runs: what that friend had when saying it.
    void LineSpeakerHolds(uint8_t player, const std::vector<net::HeldItem>& held, const net::TalkerStats& stats);
    net::TalkerStats OurTalkerStats();
    void LineSpeakerDone();

    // A line's script takes an item or note from the player talking: the part of <count> that player gives. What
    // the others give waits in TakePartyTakes.
    int32_t SpeakersShare(TESForm* form, int32_t count);
    struct PartyTake { uint8_t player; net::PlayerCommand command; };
    std::vector<PartyTake> TakePartyTakes();
}
