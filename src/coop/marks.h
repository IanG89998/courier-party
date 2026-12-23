// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace coop
{
    constexpr uint32_t kMarkKeepBeforeMs = 180000;   // what a mark keeps from before the press
    constexpr uint32_t kMarkKeepAfterMs = 20000;     // and after it
    constexpr uint32_t kMarkLongestMs = 60000;       // however often it's pressed again
    constexpr uint32_t kMarkAnswerMs = 5000;         // a friend waits this long for the host before marking alone
    constexpr uint32_t kMarkSavedWaitMs = 20000;     // for the others to say they saved it
    constexpr uint32_t kMarkNoteMs = 45000;          // how long after a press the chat box offers a note
    constexpr uint32_t kMarkPressGapMs = 1000;
    constexpr uint32_t kAutoMarkGapMs = 120000;      // between two the games make by themselves
    constexpr int kMaxAutoMarks = 12;                // in one sitting

    struct MarkPress
    {
        uint8_t player = 0;
        uint32_t at = 0;
    };

    struct MarkNote
    {
        uint32_t id = 0;
        uint16_t number = 0;
        uint8_t player = 0;
        std::string text;
    };

    // A mark whose time is over: what to write.
    struct MarkSave
    {
        uint32_t id = 0;
        uint16_t number = 0;
        uint8_t by = 0;
        bool alone = false;   // the other games weren't asked, or didn't answer
        std::string reason;   // "": a player pressed the key; "sync", "freeze": the games made it themselves
        uint32_t from = 0, at = 0, to = 0;   // our tick count
        std::vector<MarkPress> presses;
    };

    // Where the marks stand. The host numbers them and says which press joins which mark; a friend that gets no answer
    // marks alone, and takes the host's number if it still comes. No files and no game here.
    class Marks
    {
    public:
        struct Around
        {
            uint32_t now = 0;
            bool host = false, inGame = false;
            uint8_t me = 0;
            std::vector<uint8_t> others;   // players in the game besides us
            std::function<std::string(uint8_t)> nameOf;
        };

        void SetLastNumber(uint16_t number) { m_last = number; }
        // our player pressed the key `ago` ms before now
        void Press(const Around& a, uint32_t ago, uint32_t newId);
        // the game itself found something worth keeping (`reason`): saved on every PC like a press, but it has no
        // number and says nothing on the screen. A press while it runs makes it a player's mark. False: not now
        bool Auto(const Around& a, const std::string& reason, uint32_t ago, uint32_t newId);
        void Heard(const Around& a, const net::Mark& m);
        void Update(const Around& a);
        void EndNow(const Around& a);   // the game is closing: running marks end here
        // our game wrote the mark, or why it couldn't
        void Saved(const Around& a, uint32_t id, bool ok, const std::string& why);

        // the number of the mark a note typed now goes with (0: none)
        uint16_t NoteFor(uint32_t now) const;
        void SkipNote() { m_noteId = 0; }
        void AddNote(const Around& a, const std::string& text);

        std::vector<net::Mark> TakeMessages() { return std::move(m_messages); }
        std::vector<std::string> TakeNotices() { return std::move(m_notices); }
        std::vector<MarkSave> TakeSaves() { return std::move(m_saves); }
        std::vector<MarkNote> TakeNotes() { return std::move(m_notes); }
        bool Running() const { return RunningMark() != nullptr; }
        bool RunningSoFar(MarkSave& out) const;   // what would be written of it now
        uint16_t LastNumber() const { return m_last; }

    private:
        enum class Stage : uint8_t { Running, Writing, Written };
        enum class Answer : uint8_t { Waiting, Ok, Failed };
        struct Other { Answer answer = Answer::Waiting; std::string why; };
        struct Mark
        {
            uint32_t id = 0;
            uint16_t number = 0;
            uint8_t by = 0;
            bool alone = false;
            uint32_t at = 0, end = 0, writtenAt = 0;
            Stage stage = Stage::Running;
            bool ok = false, told = false;
            std::string why, reason;
            std::vector<MarkPress> presses;
            std::map<uint8_t, Other> others;
        };
        struct Asked { uint32_t id = 0; uint32_t at = 0; uint32_t sent = 0; std::string reason; };

        const Mark* RunningMark() const;
        static MarkSave SaveOf(const Mark& m);
        Mark* RunningMark() { return const_cast<Mark*>(static_cast<const Marks*>(this)->RunningMark()); }
        Mark* Find(uint32_t id);
        Mark& Begin(const Around& a, uint32_t id, uint16_t number, uint8_t by, uint32_t at, bool alone,
            const std::string& reason = "");
        void Number(const Around& a, Mark& mark, uint16_t number, uint8_t by);   // a player's from now on
        void Join(const Around& a, Mark& mark, uint8_t by, uint32_t at);
        void Tell(const Around& a, Mark& mark);
        void Expect(const Around& a, Mark& mark);
        std::string Where(const Around& a) const;

        static constexpr size_t kKept = 16;
        std::vector<Mark> m_marks;
        std::vector<Asked> m_asked;
        std::vector<net::Mark> m_messages;
        std::vector<std::string> m_notices;
        std::vector<MarkSave> m_saves;
        std::vector<MarkNote> m_notes;
        uint16_t m_last = 0;
        uint32_t m_lastPress = 0;
        bool m_pressed = false;
        uint32_t m_noteId = 0, m_noteAt = 0;
        uint32_t m_lastAuto = 0;
        int m_autos = 0;
    };
}
