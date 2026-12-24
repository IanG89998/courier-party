// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <utility>
#include <vector>

class Script;
class TESForm;
class TESObjectREFR;

namespace game
{
    // Friends' answers to a script's box (coop/box_answers.h has the rules)
    enum class BoxRole : uint8_t { None, Host, Friend };
    bool HookBoxAnswers();
    void SetBoxRole(BoxRole role);   // forgets everything when it changes

    // around each run of a script
    class BoxRun
    {
    public:
        BoxRun(const Script* script, TESObjectREFR* owner, const TESObjectREFR* container, const void* locals);
        ~BoxRun();
        BoxRun(const BoxRun&) = delete;
        BoxRun& operator=(const BoxRun&) = delete;

    private:
        struct BoxRunState* m_run = nullptr;
    };
    bool AnswerButton(const void* locals, double* result);   // the host: a friend's button, instead of ours
    void ButtonRead(TESObjectREFR* on, const void* locals, int button);   // our own

    // a friend's game
    bool InOwnAnswer();   // what runs now follows our button
    void AddAnswersCommand(const net::QuestCommand& c);
    std::vector<net::BoxAnswer> TakeBoxAnswers();
    bool KeepVarForLater(const net::ScriptVar& v);
    std::vector<net::ScriptVar> LateScriptVars();

    // the host's
    bool InFriendsAnswer();
    class OutOfFriendsAnswer   // a quest's stage is everyone's, whoever's answer set it
    {
    public:
        OutOfFriendsAnswer();
        ~OutOfFriendsAnswer();
    private:
        int m_runs, m_held;
    };
    bool FollowsMovedFriend(TESObjectREFR* who);   // a companion the script sends after the friend it has just moved
    void AnswerStartsQuest(const TESForm* quest);
    uint8_t AnswerQuestPlayer(const Script* script);   // 0: nobody's
    const char* RefuseBoxAnswer(TESObjectREFR* ref, const net::BoxAnswer& answer);
    bool GiveBoxAnswer(uint8_t player, const net::BoxAnswer& answer);
    void RunAnsweredScripts();   // each frame: where only the friend is, the game doesn't
    std::vector<std::pair<uint8_t, net::BoxAnswer>> TakeUnrunAnswers();   // our game's script didn't ask
}
