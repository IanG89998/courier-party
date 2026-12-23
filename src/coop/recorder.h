// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/mark_files.h"

#include <cstdint>
#include <string>
#include <vector>

// What each game thinks, in detail, for the last few minutes: rows of JSON in short files on the disk, so neither the
// game's address space nor a crash decides how much is kept. A mark copies the minutes it needs out of them.
namespace rec
{
    constexpr uint64_t kPieceMs = 15000;
    constexpr uint64_t kKeepMs = 285000;     // the longest mark (180 s before it, 60 s of it), and time to write it
    constexpr size_t kBufferBytes = 96 * 1024;   // twice this is all the memory it takes

    // One row's fields, in order: Fields().Num("hp", 12).Text("name", "Doc")
    class Fields
    {
    public:
        Fields& Num(const char* name, int64_t value);
        Fields& Real(const char* name, double value);   // one decimal
        Fields& Id(const char* name, uint32_t form);    // "0010A2B3"
        Fields& Text(const char* name, const std::string& value);
        Fields& Yes(const char* name, bool value);
        const std::string& Json() const { return m_json; }
        bool operator==(const Fields& o) const { return m_json == o.m_json; }

    private:
        std::string m_json;
    };

    bool Open(const std::string& folder);   // starts writing there; false: it can't
    void Row(const char* kind, const Fields& fields);   // from any thread; does nothing until Open
    void Flush();    // everything so far is with Windows after this; safe while crashing (it never waits)
    void Close();
    uint32_t Dropped();

    // For the tests and for Open: the same, on one folder, without the thread.
    std::string RowText(uint64_t wallMs, const char* kind, const Fields& fields);
    std::vector<std::string> PiecesIn(const std::string& folder);   // oldest first, full paths
    void RemoveOld(const std::string& folder, uint64_t nowMs);
    int64_t RowTime(const char* line);   // -1: not a row
    // the rows of `info`'s minutes, with names, chat and addresses taken out; false: couldn't write them
    bool CopyRows(const std::string& folder, const std::string& to, const coop::MarkInfo& info);

    // What a mark made after an unclean end needs to know, kept up to date on the disk while playing.
    bool SaveState(const std::string& path, const coop::MarkInfo& info);
    bool LoadState(const std::string& path, coop::MarkInfo& info);
    // A game that ended without closing (crashed, or was stopped) left its rows: gives the mark they belong to, ending
    // at the last row. False: nothing left over.
    bool TakeLeftover(const std::string& folder, const std::string& log, coop::MarkInfo& info);
    void ClearLeftover(const std::string& folder);
}
