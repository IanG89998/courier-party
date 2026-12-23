// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace coop
{
    // Lines of another player's conversation said by our copy of the NPC, to be heard here. Their scripts are not ours
    // to run. The end of one can come late: when the NPC next says something, which may be the first line of a
    // conversation of our own. It can come twice: a save has the line on the NPC, and it ends again once loaded.
    struct ReplayedLine
    {
        uint32_t speaker = 0, line = 0;
    };

    class ReplayedLines
    {
    public:
        static constexpr uint32_t kKeptMs = 600000;

        void Say(const ReplayedLine& said, uint32_t now)
        {
            std::lock_guard<std::mutex> lock(m_lock);
            m_lines.erase(std::remove_if(m_lines.begin(), m_lines.end(), [&](const Line& l) {
                return static_cast<int32_t>(now - l.until) >= 0 ||
                    (l.said.speaker == said.speaker && l.said.line == said.line); }), m_lines.end());
            m_lines.push_back({said, now + kKeptMs});
        }
        bool Has(const ReplayedLine& said, uint32_t now) const
        {
            std::lock_guard<std::mutex> lock(m_lock);
            for (const Line& l : m_lines)
                if (l.said.speaker == said.speaker && l.said.line == said.line &&
                    static_cast<int32_t>(now - l.until) < 0)
                    return true;
            return false;
        }
        // What a save made now may have on the NPCs: the last line of each.
        std::vector<ReplayedLine> ToSave(uint32_t now) const
        {
            std::lock_guard<std::mutex> lock(m_lock);
            std::vector<ReplayedLine> out;
            for (auto l = m_lines.rbegin(); l != m_lines.rend(); ++l)
                if (static_cast<int32_t>(now - l->until) < 0 && std::none_of(out.begin(), out.end(),
                    [&](const ReplayedLine& o) { return o.speaker == l->said.speaker; }))
                    out.push_back(l->said);
            return out;
        }

    private:
        struct Line
        {
            ReplayedLine said;
            uint32_t until;
        };
        std::vector<Line> m_lines;
        mutable std::mutex m_lock;
    };

    inline std::string ToText(const ReplayedLine& l)
    {
        char out[32];
        std::snprintf(out, sizeof(out), "said %X %X", static_cast<unsigned>(l.speaker), static_cast<unsigned>(l.line));
        return out;
    }
    inline bool FromText(const std::string& text, ReplayedLine& out)
    {
        unsigned speaker = 0, line = 0;
        if (std::sscanf(text.c_str(), "said %X %X", &speaker, &line) != 2 || !speaker || !line)
            return false;
        out = {speaker, line};
        return true;
    }
}
