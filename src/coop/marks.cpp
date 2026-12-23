// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/marks.h"

#include "coop/chat.h"

#include <algorithm>

namespace coop
{
    using net::MarkKind;

    const Marks::Mark* Marks::RunningMark() const
    {
        for (const Mark& m : m_marks)
            if (m.stage == Stage::Running)
                return &m;
        return nullptr;
    }

    Marks::Mark* Marks::Find(uint32_t id)
    {
        for (Mark& m : m_marks)
            if (m.id == id)
                return &m;
        return nullptr;
    }

    std::string Marks::Where(const Around& a) const
    {
        return a.others.size() > 1 ? "on every PC" : "on both PCs";
    }

    void Marks::Expect(const Around& a, Mark& mark)
    {
        for (uint8_t id : a.others)
            mark.others.try_emplace(id);
    }

    Marks::Mark& Marks::Begin(const Around& a, uint32_t id, uint16_t number, uint8_t by, uint32_t at, bool alone,
        const std::string& reason)
    {
        if (m_marks.size() >= kKept)
            m_marks.erase(m_marks.begin());
        Mark m;
        m.id = id;
        m.number = number;
        m.by = by;
        m.at = at;
        m.end = at + kMarkKeepAfterMs;
        m.alone = alone;
        m.reason = reason;
        m.presses.push_back({by, at});
        if (!alone)
            Expect(a, m);
        m_last = std::max(m_last, number);
        m_marks.push_back(std::move(m));
        return m_marks.back();
    }

    void Marks::Number(const Around& a, Mark& mark, uint16_t number, uint8_t by)
    {
        mark.number = number;
        mark.by = by;
        mark.reason.clear();
        m_last = std::max(m_last, number);
        m_notices.push_back((by == a.me ? std::string("Marked ") : a.nameOf(by) + " marked ") + std::to_string(number) +
            ": saving the last 3 minutes " + (mark.alone ? "on this PC" : Where(a)));
    }

    bool Marks::Auto(const Around& a, const std::string& reason, uint32_t ago, uint32_t newId)
    {
        if (RunningMark() || !m_asked.empty() || m_autos >= kMaxAutoMarks ||
            (m_autos && a.now - m_lastAuto < kAutoMarkGapMs))
            return false;
        ++m_autos;
        m_lastAuto = a.now;
        if (!newId)
            newId = 1;
        if (a.inGame && !a.host)
        {
            m_asked.push_back({newId, a.now - ago, a.now, reason});
            m_messages.push_back({MarkKind::Press, a.me, newId, newId, m_last, ago, false, reason});
            return true;
        }
        bool alone = !a.inGame || a.others.empty();
        Begin(a, newId, 0, a.me, a.now - ago, alone, reason);
        if (!alone)
            m_messages.push_back({MarkKind::Start, a.me, newId, newId, 0, ago, false, reason});
        return true;
    }

    void Marks::Join(const Around& a, Mark& mark, uint8_t by, uint32_t at)
    {
        uint32_t end = at + kMarkKeepAfterMs, last = mark.at + kMarkLongestMs;
        if (static_cast<int32_t>(end - last) > 0)
            end = last;
        if (mark.stage == Stage::Running && static_cast<int32_t>(end - mark.end) > 0)
            mark.end = end;
        if (mark.presses.size() < 32)
            mark.presses.push_back({by, at});
        if (!mark.number)
            return;   // the caller numbers it, and that says enough
        m_notices.push_back((by == a.me ? std::string("Mark ") : a.nameOf(by) + " pressed it too: mark ") +
            std::to_string(mark.number) + " is still saving, and this is in it");
    }

    void Marks::Press(const Around& a, uint32_t ago, uint32_t newId)
    {
        uint32_t at = a.now - ago;
        if (m_pressed && at - m_lastPress < kMarkPressGapMs)
            return;
        m_pressed = true;
        m_lastPress = at;
        if (!newId)
            newId = 1;
        Mark* running = RunningMark();
        if (a.inGame && !a.host)
        {
            m_asked.push_back({newId, at, a.now});
            m_messages.push_back({MarkKind::Press, a.me, newId, newId, m_last, ago, false, ""});
            return;
        }
        bool alone = !a.inGame || a.others.empty();
        uint32_t id = running ? running->id : newId;
        if (running)
        {
            if (!alone)
            {
                Expect(a, *running);
                running->alone = false;
            }
            Join(a, *running, a.me, at);
            if (!running->number)
                Number(a, *running, m_last + 1, a.me);
        }
        else
        {
            running = &Begin(a, newId, m_last + 1, a.me, at, alone);
            m_notices.push_back("Marked " + std::to_string(running->number) + ": saving the last 3 minutes " +
                (alone ? "on this PC" : Where(a)));
        }
        m_noteId = id;
        m_noteAt = at;
        if (!alone)
            m_messages.push_back({MarkKind::Start, a.me, id, newId, running->number, ago, false, ""});
    }

    void Marks::Heard(const Around& a, const net::Mark& m)
    {
        uint32_t at = a.now - m.agoMs;
        if (m.kind == MarkKind::Press)
        {
            if (!a.host)
                return;
            Mark* running = RunningMark();
            if (running)
            {
                Expect(a, *running);
                running->alone = false;
                if (m.text.empty())
                {
                    Join(a, *running, m.player, at);
                    if (!running->number)
                        Number(a, *running, std::max(m_last, m.number) + 1, m.player);
                }
            }
            else if (Find(m.id))
                return;
            else
            {
                bool pressed = m.text.empty();
                running = &Begin(a, m.id, pressed ? std::max(m_last, m.number) + 1 : 0, m.player, at, false, m.text);
                if (pressed)
                    m_notices.push_back(a.nameOf(m.player) + " marked " + std::to_string(running->number) +
                        ": saving the last 3 minutes " + Where(a));
            }
            m_messages.push_back({MarkKind::Start, m.player, running->id, m.press, running->number, m.agoMs, false, m.text});
            return;
        }
        if (m.kind == MarkKind::Start)
        {
            if (a.host)
                return;
            auto asked = std::find_if(m_asked.begin(), m_asked.end(), [&](const Asked& p) { return p.id == m.press; });
            bool mine = m.player == a.me, pressed = m.text.empty();
            if (asked != m_asked.end())
            {
                at = asked->at;
                m_asked.erase(asked);
            }
            if (mine && pressed)
            {
                m_noteId = m.id;
                m_noteAt = at;
            }
            Mark* known = Find(m.id);
            Mark* early = m.press != m.id ? Find(m.press) : nullptr;
            if (known && known->alone)
            {
                // we had given up waiting for the host and marked alone: it's a shared one after all
                known->alone = false;
                known->number = m.number;
                known->told = false;
                m_last = std::max(m_last, m.number);
                Expect(a, *known);
                known->writtenAt = a.now;
                if (m.number)
                {
                    known->reason.clear();
                    m_notices.push_back("Mark " + std::to_string(m.number) + " is " + Where(a) + " after all");
                }
                if (known->stage == Stage::Written)
                    m_messages.push_back({MarkKind::Saved, a.me, known->id, known->id, known->number, 0, known->ok, known->why});
            }
            else if (known && pressed)
            {
                Join(a, *known, m.player, at);
                if (!known->number)
                    Number(a, *known, m.number, m.player);
            }
            else if (known)
                ;   // the game's own look at something already being kept
            else
            {
                if (early && early->stage == Stage::Running)
                {
                    at = static_cast<int32_t>(early->at - at) < 0 ? early->at : at;
                    m_marks.erase(m_marks.begin() + (early - m_marks.data()));
                }
                // number 0: the game's own, which is quiet
                Mark& begun = Begin(a, m.id, m.number, m.player, at, false, m.number ? "" : m.text);
                if (m.number)
                    m_notices.push_back((mine ? std::string("Marked ") : a.nameOf(m.player) + " marked ") +
                        std::to_string(begun.number) + ": saving the last 3 minutes " + Where(a));
            }
            return;
        }
        if (m.kind == MarkKind::Saved)
        {
            Mark* mark = Find(m.id);
            if (!mark || m.player == a.me)
                return;
            Other& other = mark->others[m.player];
            bool late = mark->told && other.answer == Answer::Waiting;
            other.answer = m.ok ? Answer::Ok : Answer::Failed;
            other.why = m.text;
            if (late && mark->number)
                m_notices.push_back("Mark " + std::to_string(mark->number) + (m.ok ? " is saved on " : " wasn't saved on ") +
                    a.nameOf(m.player) + "'s PC" + (m.ok ? " too" : ": " + m.text));
            return;
        }
        if (m.kind == MarkKind::Note)
            if (Mark* mark = Find(m.id); mark && m.player != a.me && m_notes.size() < 32)
                m_notes.push_back({m.id, mark->number, m.player, m.text});
    }

    void Marks::Update(const Around& a)
    {
        for (size_t i = 0; i < m_asked.size();)
        {
            Asked p = m_asked[i];
            if (a.inGame && a.now - p.sent < kMarkAnswerMs)
            {
                ++i;
                continue;
            }
            m_asked.erase(m_asked.begin() + i);
            Mark* running = RunningMark();
            if (!p.reason.empty())
            {
                if (!running)
                    Begin(a, p.id, 0, a.me, p.at, true, p.reason);
                continue;
            }
            if (running)
            {
                Join(a, *running, a.me, p.at);
                if (!running->number)
                    Number(a, *running, m_last + 1, a.me);
            }
            else
            {
                running = &Begin(a, p.id, m_last + 1, a.me, p.at, true);
                m_notices.push_back("Marked " + std::to_string(running->number) + " on this PC only: no answer from " +
                    (a.inGame ? a.nameOf(0) + "'s PC" : std::string("the host's PC")));
            }
            m_noteId = running->id;
            m_noteAt = p.at;
        }
        for (Mark& m : m_marks)
        {
            if (m.stage == Stage::Running && static_cast<int32_t>(a.now - m.end) >= 0)
            {
                m.stage = Stage::Writing;
                m_saves.push_back(SaveOf(m));
            }
            else if (m.stage == Stage::Written && !m.told)
                Tell(a, m);
        }
    }

    MarkSave Marks::SaveOf(const Mark& m)
    {
        MarkSave save;
        save.id = m.id;
        save.number = m.number;
        save.by = m.by;
        save.alone = m.alone;
        save.reason = m.reason;
        save.from = m.at - kMarkKeepBeforeMs;
        save.at = m.at;
        save.to = m.end;
        save.presses = m.presses;
        return save;
    }

    bool Marks::RunningSoFar(MarkSave& out) const
    {
        const Mark* m = RunningMark();
        if (m)
            out = SaveOf(*m);
        return m != nullptr;
    }

    void Marks::EndNow(const Around& a)
    {
        for (Mark& m : m_marks)
            if (m.stage == Stage::Running)
                m.end = a.now;
        Update(a);
    }

    void Marks::Saved(const Around& a, uint32_t id, bool ok, const std::string& why)
    {
        Mark* m = Find(id);
        if (!m || m->stage != Stage::Writing)
            return;   // or a copy kept while the game stood still: the whole one follows
        m->stage = Stage::Written;
        m->ok = ok;
        m->why = CleanChat(why);
        m->writtenAt = a.now;
        if (!m->alone && a.inGame)
            m_messages.push_back({MarkKind::Saved, a.me, m->id, m->id, m->number, 0, ok, m->why});
    }

    void Marks::Tell(const Around& a, Mark& m)
    {
        bool waiting = false;
        std::string silent, failed;
        for (const auto& [id, other] : m.others)
        {
            bool here = std::find(a.others.begin(), a.others.end(), id) != a.others.end();
            if (other.answer == Answer::Waiting)
            {
                waiting = waiting || here;
                silent += (silent.empty() ? "" : ", ") + a.nameOf(id) + "'s PC";
            }
            else if (other.answer == Answer::Failed)
                failed += (failed.empty() ? "" : "; ") + a.nameOf(id) + "'s PC (" + other.why + ")";
        }
        if (waiting && a.now - m.writtenAt < kMarkSavedWaitMs)
            return;
        m.told = true;
        if (!m.number)
            return;
        std::string line = "Mark " + std::to_string(m.number);
        if (m.ok && silent.empty() && failed.empty())
            line += m.alone ? " saved on this PC" : " saved";
        else
        {
            line += m.ok ? " saved here" : " NOT saved here (" + m.why + ")";
            if (!failed.empty())
                line += ", but not on " + failed;
            if (!silent.empty())
                line += "; no answer from " + silent;
        }
        m_notices.push_back(line);
    }

    uint16_t Marks::NoteFor(uint32_t now) const
    {
        if (!m_noteId || now - m_noteAt > kMarkNoteMs)
            return 0;
        for (const Mark& m : m_marks)
            if (m.id == m_noteId)
                return m.number;
        return 0;
    }

    void Marks::AddNote(const Around& a, const std::string& text)
    {
        std::string clean = CleanChat(text);
        Mark* m = Find(m_noteId);
        if (!m || clean.empty())
            return;
        m_noteId = 0;
        m_notes.push_back({m->id, m->number, a.me, clean});
        if (!m->alone && a.inGame)
            m_messages.push_back({MarkKind::Note, a.me, m->id, m->id, m->number, 0, true, clean});
    }
}
