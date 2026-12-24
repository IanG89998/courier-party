// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <string>
#include <vector>

namespace coop
{
    constexpr uint8_t kQuestRunning = 0x01;
    constexpr uint8_t kQuestCompleted = 0x02;
    constexpr uint8_t kQuestShown = 0x20;
    constexpr uint8_t kQuestFailed = 0x40;

    struct DetachedSlot
    {
        void** slot;
        void* script;
        bool putBack = false;
    };

    template <typename F> auto WithDetachedPutBack(std::vector<DetachedSlot>& detached, F f)
    {
        for (DetachedSlot& d : detached)
            if ((d.putBack = !*d.slot))
                *d.slot = d.script;
        auto result = f();
        for (DetachedSlot& d : detached)
            if (d.putBack)
            {
                *d.slot = nullptr;
                d.putBack = false;
            }
        return result;
    }

    struct QuestNews
    {
        bool added = false;
        bool completed = false;
        bool failed = false;
        std::vector<uint32_t> shown;
        std::vector<uint32_t> finished;
    };

    QuestNews CompareQuest(const net::QuestState& before, const net::QuestState& after);

    bool IsGameFile(const std::string& name);
    bool FromGameFile(uint32_t formId, const std::vector<std::string>& loadOrder);
    bool IsPerPlayerQuest(uint32_t formId, const std::vector<std::string>& loadOrder);
    // Old World Blues' stealth suit. Its quest does nothing while this variable is set: the pick-up that brings the
    // robot scorpions sets it, for the 27 s until Mobius has spoken, and only the host's scorpion quest ends that.
    constexpr uint32_t kStealthSuitQuest = 0x00BE3D, kSuitQuietVar = 47;
    constexpr uint32_t kSuitQuietMs = 27000;
    // Whether "the player" is in combat, for the quests that run for each player: a friend's game holds its copies of
    // the host's NPCs out of combat, so the host says it. Nobody who is down is: a stimpak wouldn't get them up.
    constexpr bool InCombatForOwnQuest(bool gameSaysSo, bool hostSaysSo, bool down)
    {
        return !down && (gameSaysSo || hostSaysSo);
    }
    // whether a friend's suit has been quiet for long enough; <since> is when it was first seen so, 0 when it wasn't
    bool SuitQuietEnds(bool quiet, uint32_t now, uint32_t& since);
    // whether this spell, which the story casts on "the player", is meant for every player: the rest after a DLC's start
    // or end, or a long scene. The others follow what one player wears, carries or has learned.
    bool HealsEveryone(uint32_t spell, const std::vector<std::string>& loadOrder);
    bool HostRunsQuestsOf(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods);
    // whether the host's values of this quest's script variables go to friends
    bool SharesVariablesOf(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods);
    // whether what a friend's own objects' scripts set in this quest counts in the host's game
    bool TakesFriendProgress(uint32_t formId, const std::vector<std::string>& loadOrder,
        const std::vector<std::string>& questMods);
    // whether what this object's script notes when a friend is there counts only once the host's player has been there
    bool WaitsForHost(uint32_t script, const std::vector<std::string>& loadOrder);
    // whether an area with this script, stepped into by a friend, is run by the host's game too
    bool RunsForFriend(uint32_t script, const std::vector<std::string>& loadOrder);
    // whether this object's script takes people away, or kills them, once "the player" is far enough off not to see it:
    // that is, every player
    bool WaitsTillAllAreAway(uint32_t script, const std::vector<std::string>& loadOrder);
    std::vector<std::string> WithStoryMods(const std::vector<std::string>& listed,
        const std::vector<std::string>& loadOrder);
}
