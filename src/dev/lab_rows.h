// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace dev
{
    // What the lab's NPC list says about one of a friend's actors.
    enum class LabNpcRow
    {
        Own,        // the actor itself, keyed by the host's reference
        Skip,       // our copy stands in for it and is listed under the same key
        NotThere,   // switched off for a copy that is parked: the host's NPC is not in this game
    };

    // A friend switches its own NPC off when the host's game rolled a different one, and shows a copy of the host's
    // while it is near (npcs.cpp). The switched-off one is not what the player sees, so it is never read as the NPC.
    inline LabNpcRow LabRowFor(bool switchedOffForCopy, bool copyMade)
    {
        if (!switchedOffForCopy)
            return LabNpcRow::Own;
        return copyMade ? LabNpcRow::Skip : LabNpcRow::NotThere;
    }
}
