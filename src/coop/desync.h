// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace coop
{
    constexpr uint32_t kDesyncGraceMs = 5000;
    constexpr uint32_t kDesyncGoneMs = 3000;
    constexpr size_t kMaxDesyncs = 512;

    enum class DesyncKind : uint8_t { Npc, Item, Door, Quest, Variable, Weather, Effect };
    enum class DesyncAspect : uint8_t { Life, Place, Health, There, Door, Gear, Height, Stage, Screen };

    struct Disagreement
    {
        DesyncKind kind = DesyncKind::Npc;
        uint32_t ref = 0;
        DesyncAspect aspect = DesyncAspect::Place;
        std::string detail;
        std::string about;   // for the logs: its name, how far away, whether it is loaded here
    };

    struct DesyncEvent
    {
        Disagreement what;
        bool started = true;
        uint32_t lastedMs = 0;
    };

    struct DesyncCounts
    {
        uint16_t npcs = 0, items = 0, doors = 0, quests = 0, weather = 0;
        bool operator==(const DesyncCounts& o) const = default;
        uint32_t Total() const { return uint32_t(npcs) + items + doors + quests + weather; }
    };

    class DesyncTracker
    {
    public:
        void Saw(const Disagreement& d, uint32_t now);
        std::vector<DesyncEvent> Sweep(uint32_t now);
        DesyncCounts Lasting() const;
        void Clear() { m_entries.clear(); }

    private:
        struct Entry
        {
            Disagreement what;
            uint32_t firstSeen = 0, lastSeen = 0;
            bool reported = false;
        };
        std::map<std::tuple<DesyncKind, uint32_t, DesyncAspect>, Entry> m_entries;
    };

    const char* DesyncKindName(DesyncKind kind);

    // How long it must last before it counts, past what puts it right by itself: quests are sent again in turns that
    // take most of a minute, a companion is dressed again a few times.
    uint32_t DesyncGraceMs(const Disagreement& d);
    // Not seen for this long: over. Quests, variables and the screen are looked at every few seconds, the rest every second.
    uint32_t DesyncGoneMs(DesyncKind kind);
    // For the screen and the count, or only for the log: nobody sees a script's variable, and a screen effect may be
    // one player's own (a drug, a perk)
    inline bool PlayersNotice(DesyncKind kind) { return kind != DesyncKind::Variable && kind != DesyncKind::Effect; }

    // What differs between our screen and the host's while both stand in one place: the weather a script forces (`ref`
    // is ours, or the host's when we have none) and the effects only one of them has.
    std::vector<Disagreement> CompareScreens(uint32_t ourForced, const std::vector<uint32_t>& ours, uint32_t hostForced,
        const std::vector<uint32_t>& host);

    // A value each player's game keeps for itself (known_differences.h). `variable`: "" asks about the whole quest.
    bool IsOwnValue(uint32_t quest, const std::string& variable, const std::vector<std::string>& loadOrder);
}
