// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace game
{
    // In a friend's game the host runs the quests' own scripts, but objects' scripts run in both. One that acts on
    // the friend (a trigger stepped into, an item picked up) sets quest variables the host never sees set, because
    // there the friend isn't the player. These are read off as the script runs and sent to the host, which does the
    // same to its own: a counter counts, any other variable takes the value.
    // After Sufficingpit29's hook of the same function in New Vegas Co-op pull requests 9 to 14.
    bool HookFriendProgress();
    using QuestAccept = std::function<bool(uint32_t quest)>;
    // our game is a friend's: note them from now on (null: stop)
    void NoteFriendProgress(QuestAccept accept);
    // the host's: a script gave our player an item, and friends the same one; the item's script then runs in each game,
    // for one find
    void GaveEveryone();
    std::vector<net::QuestProgress> TakeFriendProgress();
    void EnteredTrigger(uint32_t ref);   // our player stepped into it

#ifdef NVCOOP_LAB
    void LabFriendProgress(bool on);   // off: as before this was added
#endif

    enum class ProgressResult { Done, Already, Refused };
    // the host's: do the same here. <now>: the variables' values here afterwards
    ProgressResult ApplyFriendProgress(const net::QuestProgress& p, const QuestAccept& accept,
        std::vector<net::ScriptVar>& now);
}
