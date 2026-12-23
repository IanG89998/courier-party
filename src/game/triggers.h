// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace coop { class Coop; struct Pose; }
namespace game
{
    class StandIns;

    // Trigger boxes run in each player's game for that player. Two things go wrong there in co-op:
    // - a box that acts on "anyone but the player and their companions" takes another player's character for a
    //   stranger. The scripts are told it is a companion (GetPlayerTeammate).
    // - a quest starts or ends, through another player, while ours stands in a box whose script asks for that quest.
    //   Our player then steps out and in again, for the script alone.
    bool WatchTriggers(const StandIns& standIns);
    void UpdateTriggers(bool inGame);
    void ForgetTriggers();
    void StepInAgain(TESObjectREFR* box);   // runs its script as if our player had just stepped in
    // Areas a friend steps into (coop::RunsForFriend): the friend's game says so, and the host's runs the area's script
    // once itself, by its own marks and quests. What such a script does to "the player" isn't done to the host's.
    void UpdateAreas(coop::Coop& coop, uint32_t now);
    // Where the others are, each frame, in either game: someone who leaves once "the player" is far off waits till all are
    // (coop::WaitsTillAllAreAway)
    void SetOthersAt(const std::vector<coop::Pose>& others);
    // set around each run of an object's script: that a friend set it going, here at the host
    class AreaScriptRun
    {
    public:
        explicit AreaScriptRun(uint32_t script);
        ~AreaScriptRun();
        AreaScriptRun(const AreaScriptRun&) = delete;
        AreaScriptRun& operator=(const AreaScriptRun&) = delete;

    private:
        int m_before = 0;
        bool m_holds = false;
    };
#ifdef NVCOOP_LAB
    bool LabStep(uint32_t ref, uint32_t events);   // marks these events by our player on a reference, runs its script
    std::string LabRefVars(uint32_t ref);   // the variables of the script on a reference
#endif
}
