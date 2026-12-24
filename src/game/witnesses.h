// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

class TESObjectREFR;

namespace game
{
    // An attack or a murder costs reputation when anyone near notices the one who did it. The game asks everyone in
    // the area, whatever their side, and so it asked the other players' characters too: they always notice a player
    // beside them, and a kill nobody else saw cost the party its standing. They are no witnesses now.
    bool InstallWitnesses();

    // A friend's kill is made in the host's game as its own player's kill. The witnesses of this murder are asked about
    // the friend's character instead, and turn on it. Null: our own player did it.
    void NoteMurderer(const TESObjectREFR* victim, const TESObjectREFR* friendsCharacter);
}
