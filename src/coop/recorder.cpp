// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/recorder.h"

#include "coop/marks.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <share.h>

namespace rec
{
    namespace
    {
        // Two fixed buffers: rows go into one while the other is written. No heap, so a crash can still write them.
        char g_buffer[2][kBufferBytes];
        size_t g_used = 0;
        int g_filling = 0;
        std::mutex g_rowMutex;    // the filling buffer
        std::mutex g_fileMutex;   // the file, and the other buffer
        std::string g_folder;
        HANDLE g_file = INVALID_HANDLE_VALUE;
        uint64_t g_pieceStart = 0;
        std::atomic<bool> g_open{false};
        std::atomic<uint32_t> g_dropped{0};
        HANDLE g_wake = nullptr;

        std::string PiecePath(const std::string& folder, uint64_t start)
        {
            char name[48];
            std::snprintf(name, sizeof(name), "\\rows-%013llu.jsonl", static_cast<unsigned long long>(start));
            return folder + name;
        }

        uint64_t PieceStart(const std::string& path)
        {
            size_t at = path.find_last_of('\\');
            const char* name = path.c_str() + (at == std::string::npos ? 0 : at + 1);
            return std::strncmp(name, "rows-", 5) == 0 ? std::strtoull(name + 5, nullptr, 10) : 0;
        }

        // Under g_fileMutex.
        void WriteOut(bool mayTurnPage)
        {
            const char* from = nullptr;
            size_t size = 0;
            {
                std::unique_lock lock(g_rowMutex, std::defer_lock);
                if (mayTurnPage)
                    lock.lock();
                else if (!lock.try_lock())
                    return;   // crashing inside Row: that row is lost, not the rest
                from = g_buffer[g_filling];
                size = g_used;
                g_filling ^= 1;
                g_used = 0;
            }
            uint64_t now = coop::WallMs();
            if (mayTurnPage && (g_file == INVALID_HANDLE_VALUE || now - g_pieceStart >= kPieceMs))
            {
                if (g_file != INVALID_HANDLE_VALUE)
                    CloseHandle(g_file);
                g_file = CreateFileA(PiecePath(g_folder, now).c_str(), GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, 0, nullptr);
                g_pieceStart = now;
                RemoveOld(g_folder, now);
            }
            DWORD wrote = 0;
            if (size && (g_file == INVALID_HANDLE_VALUE ||
                    !WriteFile(g_file, from, static_cast<DWORD>(size), &wrote, nullptr) || wrote != size))
                g_dropped += static_cast<uint32_t>(std::count(from, from + size, '\n'));
        }

        DWORD WINAPI Writer(void*)
        {
            while (g_open.load())
            {
                WaitForSingleObject(g_wake, 500);
                std::lock_guard lock(g_fileMutex);
                if (g_open.load())
                    WriteOut(true);
            }
            return 0;
        }

        std::string Escaped(std::string s)
        {
            for (char& c : s)
                if (c == '\n' || c == '\r')
                    c = ' ';
            return s;
        }
    }

    Fields& Fields::Num(const char* name, int64_t value)
    {
        m_json += (m_json.empty() ? "\"" : ",\"") + std::string(name) + "\":" + std::to_string(value);
        return *this;
    }

    Fields& Fields::Real(const char* name, double value)
    {
        char text[48];
        std::snprintf(text, sizeof(text), "%.1f", value);
        bool number = value == value && value > -1e12 && value < 1e12;
        m_json += (m_json.empty() ? "\"" : ",\"") + std::string(name) + "\":" + (number ? text : "null");
        return *this;
    }

    Fields& Fields::Id(const char* name, uint32_t form)
    {
        char text[16];
        std::snprintf(text, sizeof(text), "%08X", form);
        return Text(name, text);
    }

    Fields& Fields::Text(const char* name, const std::string& value)
    {
        m_json += (m_json.empty() ? "\"" : ",\"") + std::string(name) + "\":" + coop::JsonText(value);
        return *this;
    }

    Fields& Fields::Yes(const char* name, bool value) { return Num(name, value ? 1 : 0); }

    std::string RowText(uint64_t wallMs, const char* kind, const Fields& fields)
    {
        return "{\"t\":" + std::to_string(wallMs) + ",\"k\":\"" + kind + "\"" + (fields.Json().empty() ? "" : ",") +
            fields.Json() + "}\n";
    }

    void Row(const char* kind, const Fields& fields)
    {
        if (!g_open.load())
            return;
        std::string row = RowText(coop::WallMs(), kind, fields);
        std::lock_guard lock(g_rowMutex);
        if (g_used + row.size() > kBufferBytes)
        {
            ++g_dropped;
            return;
        }
        std::memcpy(g_buffer[g_filling] + g_used, row.data(), row.size());
        g_used += row.size();
        if (g_used > kBufferBytes / 2)
            SetEvent(g_wake);
    }

    uint32_t Dropped() { return g_dropped.load(); }

    void Flush()
    {
        if (!g_open.load())
            return;
        std::unique_lock lock(g_fileMutex, std::defer_lock);
        for (int i = 0; i < 50 && !lock.try_lock(); ++i)
            Sleep(2);
        if (lock.owns_lock())
            WriteOut(false);
    }

    bool Open(const std::string& folder)
    {
        CreateDirectoryA(folder.c_str(), nullptr);
        std::lock_guard lock(g_fileMutex);
        if (g_open.load())
            return true;
        g_folder = folder;
        if (!g_wake)
            g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_open.store(true);
        WriteOut(true);
        HANDLE thread = g_file == INVALID_HANDLE_VALUE || !g_wake ? nullptr :
            CreateThread(nullptr, 64 * 1024, Writer, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        g_open.store(thread != nullptr);
        if (thread)
            CloseHandle(thread);
        return thread != nullptr;
    }

    void Close()
    {
        std::lock_guard lock(g_fileMutex);
        if (!g_open.exchange(false))
            return;
        WriteOut(true);
        if (g_file != INVALID_HANDLE_VALUE)
            CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
        SetEvent(g_wake);
    }

    std::vector<std::string> PiecesIn(const std::string& folder)
    {
        std::vector<std::string> out;
        WIN32_FIND_DATAA found;
        HANDLE h = FindFirstFileA((folder + "\\rows-*.jsonl").c_str(), &found);
        if (h == INVALID_HANDLE_VALUE)
            return out;
        do
            out.push_back(folder + "\\" + found.cFileName);
        while (FindNextFileA(h, &found));
        FindClose(h);
        std::sort(out.begin(), out.end());
        return out;
    }

    void RemoveOld(const std::string& folder, uint64_t nowMs)
    {
        std::vector<std::string> pieces = PiecesIn(folder);
        // a piece's last row is no later than the next one's start
        for (size_t i = 0; i + 1 < pieces.size(); ++i)
            if (PieceStart(pieces[i + 1]) + kKeepMs < nowMs)
                DeleteFileA(pieces[i].c_str());
    }

    int64_t RowTime(const char* line)
    {
        return std::strncmp(line, "{\"t\":", 5) == 0 ? std::strtoll(line + 5, nullptr, 10) : -1;
    }

    bool CopyRows(const std::string& folder, const std::string& to, const coop::MarkInfo& info)
    {
        std::FILE* out = _fsopen(to.c_str(), "wb", _SH_DENYWR);
        if (!out)
            return false;
        bool ok = true;
        std::vector<char> line(16 * 1024);
        for (const std::string& piece : PiecesIn(folder))
        {
            if (PieceStart(piece) > info.to)
                break;
            std::FILE* in = _fsopen(piece.c_str(), "rb", _SH_DENYNO);
            if (!in)
                continue;
            while (std::fgets(line.data(), static_cast<int>(line.size()), in))
            {
                int64_t at = RowTime(line.data());
                size_t length = std::strlen(line.data());
                // a row cut short by a crash has no end: it's left out
                if (at >= static_cast<int64_t>(info.from) && at <= static_cast<int64_t>(info.to) && length > 2 &&
                    line[length - 1] == '\n' && line[length - 2] == '}')
                    ok = std::fputs(coop::ScrubLine(line.data(), info.names).c_str(), out) >= 0 && ok;
            }
            std::fclose(in);
        }
        return std::fclose(out) == 0 && ok;
    }

    // ---- after an unclean end

    bool SaveState(const std::string& path, const coop::MarkInfo& m)
    {
        std::string text = "mark 1\n";
        auto add = [&](const char* name, const std::string& value) { text += std::string(name) + " " + Escaped(value) + "\n"; };
        auto num = [&](const char* name, auto value) { add(name, std::to_string(value)); };
        num("id", m.id);
        num("number", m.number);
        add("reason", m.reason);
        add("ended", m.ended);
        add("by", m.by);
        add("role", m.role);
        num("alone", m.alone ? 1 : 0);
        num("at", m.at);
        num("from", m.from);
        num("to", m.to);
        for (const auto& [who, at] : m.presses)
            add("press", std::to_string(at) + " " + who);
        num("clock", m.clockKnown ? 1 : 0);
        num("offset", m.clockOffsetMs);
        num("trip", m.clockTripMs);
        add("version", m.version);
        num("protocol", m.protocol);
        for (const auto& [name, with] : m.names)
            add("name", with + "\t" + name);
        text += "end\n";
        // written beside it and moved over it, so a crash halfway leaves the old one
        std::string fresh = path + ".new";
        std::FILE* f = _fsopen(fresh.c_str(), "wb", _SH_DENYWR);
        if (!f)
            return false;
        bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        ok = std::fclose(f) == 0 && ok;
        return ok && MoveFileExA(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    bool LoadState(const std::string& path, coop::MarkInfo& m)
    {
        std::FILE* f = _fsopen(path.c_str(), "rb", _SH_DENYNO);
        if (!f)
            return false;
        char buffer[1024];
        bool first = true, whole = false;
        m = {};
        while (std::fgets(buffer, sizeof(buffer), f))
        {
            std::string line(buffer);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
                line.pop_back();
            if (first && line != "mark 1")
                break;
            first = false;
            if (line == "end")
            {
                whole = true;
                break;
            }
            size_t space = line.find(' ');
            if (space == std::string::npos)
                continue;
            std::string name = line.substr(0, space), value = line.substr(space + 1);
            uint64_t number = std::strtoull(value.c_str(), nullptr, 10);
            if (name == "id") m.id = static_cast<uint32_t>(number);
            else if (name == "number") m.number = static_cast<uint16_t>(number);
            else if (name == "reason") m.reason = value;
            else if (name == "ended") m.ended = value;
            else if (name == "by") m.by = value;
            else if (name == "role") m.role = value;
            else if (name == "alone") m.alone = number != 0;
            else if (name == "at") m.at = number;
            else if (name == "from") m.from = number;
            else if (name == "to") m.to = number;
            else if (name == "clock") m.clockKnown = number != 0;
            else if (name == "offset") m.clockOffsetMs = std::strtoll(value.c_str(), nullptr, 10);
            else if (name == "trip") m.clockTripMs = static_cast<uint32_t>(number);
            else if (name == "version") m.version = value;
            else if (name == "protocol") m.protocol = static_cast<uint32_t>(number);
            else if (name == "press")
            {
                if (size_t gap = value.find(' '); gap != std::string::npos)
                    m.presses.push_back({value.substr(gap + 1), number});
            }
            else if (name == "name")
            {
                if (size_t tab = value.find('\t'); tab != std::string::npos)
                    m.names.push_back({value.substr(tab + 1), value.substr(0, tab)});
            }
        }
        std::fclose(f);
        return whole;
    }

    bool TakeLeftover(const std::string& folder, const std::string& log, coop::MarkInfo& info)
    {
        std::vector<std::string> pieces = PiecesIn(folder);
        if (pieces.empty() || !LoadState(folder + "\\state.txt", info))
            return false;
        int64_t last = -1;
        char line[4096];
        for (size_t i = pieces.size(); i > 0 && last < 0; --i)
            if (std::FILE* in = _fsopen(pieces[i - 1].c_str(), "rb", _SH_DENYNO))
            {
                while (std::fgets(line, sizeof(line), in))
                    last = std::max(last, RowTime(line));
                std::fclose(in);
            }
        if (last < 0)
            return false;
        bool crashed = false;
        if (std::FILE* in = _fsopen(log.c_str(), "rb", _SH_DENYNO))
        {
            while (!crashed && std::fgets(line, sizeof(line), in))
                crashed = std::strstr(line, " ERROR CRASH: ") != nullptr;
            std::fclose(in);
        }
        info.to = static_cast<uint64_t>(last) + 2000;   // and what the log says about the crash itself
        if (info.number == 0 && info.presses.empty())
        {
            // no mark was running: the end is the moment to look at
            info.at = static_cast<uint64_t>(last);
            info.from = info.at - coop::kMarkKeepBeforeMs;
            info.by = info.role;
            info.reason = crashed ? "crash" : "stopped";
        }
        info.ended = crashed ? "crash" : "stopped";
        info.alone = info.alone || info.id == 0;   // a mark that ran is on the other PCs too
        return true;
    }

    void ClearLeftover(const std::string& folder)
    {
        for (const std::string& piece : PiecesIn(folder))
            DeleteFileA(piece.c_str());
        DeleteFileA((folder + "\\state.txt").c_str());
        DeleteFileA((folder + "\\state.txt.new").c_str());
    }
}
