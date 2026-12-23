// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace coop
{
    // Names, addresses and chat never go into a mark's files: `names` holds each player's name and what to write
    // instead. Lines that hold chat keep only that there was some.
    using ScrubNames = std::vector<std::pair<std::string, std::string>>;
    std::string ScrubLine(std::string line, const ScrubNames& names);

    // The time at the start of a log line ("21:03:55.120 INFO ..."), in ms since midnight; -1 for any other line.
    int64_t LogLineTime(const char* line);
    // Whether a time of day lies in a span of under 12 hours that may cross midnight.
    bool InSpan(int64_t time, int64_t from, int64_t to);

    struct MarkInfo
    {
        uint32_t id = 0;
        uint16_t number = 0;
        std::string reason = "mark";   // or what else saved it
        std::string ended;             // "crash" or "stopped": the game ended before the mark did
        std::string by;                // "host", "player 1"
        std::string role;              // whose PC this is: "host", "player 1", "alone"
        bool alone = false;
        uint64_t at = 0, from = 0, to = 0;   // this PC's clock, ms since 1970 (UTC)
        std::vector<std::pair<std::string, uint64_t>> presses;
        bool clockKnown = false;
        int64_t clockOffsetMs = 0;     // add to this PC's times to get the host's
        uint32_t clockTripMs = 0;
        std::string version;
        uint32_t protocol = 0;
        ScrubNames names;
    };

    uint64_t WallMs();   // this PC's clock, ms since 1970 (UTC); the log's times are the same clock, local time
    std::string MarkFolderName(const MarkInfo& info);
    std::string MarkJson(const MarkInfo& info);
    std::string JsonText(const std::string& text);

    // Writes <root>\<folder>\mark.json and log.txt (the log's lines from info.from to info.to). Returns the folder,
    // or nothing and why.
    // rowsFolder: where the recorder keeps its rows (rows.jsonl), "" for none.
    std::string WriteMark(const std::string& root, const MarkInfo& info, const std::string& logPath, std::string& why,
        const std::string& rowsFolder = "");
    // Marks the games made themselves (sync, freeze, crash, stopped): all but the newest `keep` go. A player's stay.
    size_t PruneAutoMarks(const std::string& root, size_t keep);
    void RemoveMark(const std::string& folder);
    bool AddMarkNote(const std::string& folder, const std::string& who, const std::string& text);
    // The highest number among marks made in the last 12 hours, so a restart doesn't start again at 1.
    uint16_t LastMarkNumber(const std::string& root);
}
