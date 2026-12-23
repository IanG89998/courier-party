// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/desync.h"
#include "coop/known_differences.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace coop
{
    void DesyncTracker::Saw(const Disagreement& d, uint32_t now)
    {
        auto key = std::make_tuple(d.kind, d.ref, d.aspect);
        auto it = m_entries.find(key);
        if (it == m_entries.end())
        {
            if (m_entries.size() >= kMaxDesyncs)
                return;
            it = m_entries.emplace(key, Entry{d, now, now, false}).first;
        }
        else if (now - it->second.lastSeen > DesyncGoneMs(d.kind))
            it->second.firstSeen = now;
        it->second.what.detail = d.detail;
        it->second.what.about = d.about;
        it->second.lastSeen = now;
    }

    std::vector<DesyncEvent> DesyncTracker::Sweep(uint32_t now)
    {
        std::vector<DesyncEvent> out;
        for (auto it = m_entries.begin(); it != m_entries.end();)
        {
            Entry& e = it->second;
            if (now - e.lastSeen > DesyncGoneMs(e.what.kind))
            {
                if (e.reported)
                    out.push_back({e.what, false, e.lastSeen - e.firstSeen});
                it = m_entries.erase(it);
                continue;
            }
            if (!e.reported && e.lastSeen - e.firstSeen >= DesyncGraceMs(e.what))
            {
                e.reported = true;
                out.push_back({e.what, true, e.lastSeen - e.firstSeen});
            }
            ++it;
        }
        return out;
    }

    DesyncCounts DesyncTracker::Lasting() const
    {
        DesyncCounts c;
        for (const auto& [key, e] : m_entries)
            if (e.reported && PlayersNotice(e.what.kind))
            {
                uint16_t& n = e.what.kind == DesyncKind::Npc ? c.npcs : e.what.kind == DesyncKind::Item ? c.items :
                    e.what.kind == DesyncKind::Door ? c.doors : e.what.kind == DesyncKind::Quest ? c.quests : c.weather;
                if (n < 0xFFFF)
                    ++n;
            }
        return c;
    }

    const char* DesyncKindName(DesyncKind kind)
    {
        switch (kind)
        {
        case DesyncKind::Npc: return "NPC";
        case DesyncKind::Item: return "item";
        case DesyncKind::Door: return "door";
        case DesyncKind::Quest: return "quest";
        case DesyncKind::Weather: return "weather";
        case DesyncKind::Effect: return "screen effect";
        default: return "script variable of";
        }
    }

    uint32_t DesyncGraceMs(const Disagreement& d)
    {
        if (d.kind == DesyncKind::Weather || d.kind == DesyncKind::Effect)
            return 120000;   // one player may walk into a storm or a dark cave well before the other
        return d.kind == DesyncKind::Quest ? 60000 : d.kind == DesyncKind::Variable ? 15000 :
            d.aspect == DesyncAspect::Gear ? 20000 : kDesyncGraceMs;
    }

    uint32_t DesyncGoneMs(DesyncKind kind)
    {
        return kind == DesyncKind::Npc || kind == DesyncKind::Item || kind == DesyncKind::Door ? kDesyncGoneMs : 4 * kDesyncGoneMs;
    }

    std::vector<Disagreement> CompareScreens(uint32_t ourForced, const std::vector<uint32_t>& ours, uint32_t hostForced,
        const std::vector<uint32_t>& host)
    {
        std::vector<Disagreement> out;
        if (ourForced != hostForced)
        {
            char other[64] = "";
            if (ourForced && hostForced)
                snprintf(other, sizeof(other), "a script holds it here, and %08X in the host's game", hostForced);
            out.push_back({DesyncKind::Weather, ourForced ? ourForced : hostForced, DesyncAspect::Screen, other[0] ? other :
                ourForced ? "a script holds it here only" : "a script holds it in the host's game only", ""});
        }
        auto only = [&](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, const char* text) {
            for (uint32_t effect : a)
                if (std::find(b.begin(), b.end(), effect) == b.end())
                    out.push_back({DesyncKind::Effect, effect, DesyncAspect::Screen, text, ""});
        };
        only(ours, host, "here only");
        only(host, ours, "in the host's game only");
        return out;
    }

    bool IsOwnValue(uint32_t quest, const std::string& variable, const std::vector<std::string>& loadOrder)
    {
        const size_t index = quest >> 24;
        if (index >= loadOrder.size())
            return false;
        const char* mod = loadOrder[index].c_str();
        for (const KnownQuest& q : kOwnQuests)
            if (q.quest == (quest & 0xFFFFFF) && _stricmp(q.mod, mod) == 0)
                return true;
        for (const KnownVariable& v : kOwnVariables)
            if (!variable.empty() && v.quest == (quest & 0xFFFFFF) && _stricmp(v.variable, variable.c_str()) == 0 &&
                _stricmp(v.mod, mod) == 0)
                return true;
        return false;
    }
}
