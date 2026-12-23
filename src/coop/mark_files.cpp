// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/mark_files.h"

#include "coop/recorder.h"
#include "coop/video.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace coop
{
    namespace
    {
        constexpr int64_t kDayMs = 24 * 3600 * 1000;
        constexpr long kTailBytes = 24 * 1024 * 1024;   // the most of the log that is read back

        bool WordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
        bool Digit(char c) { return c >= '0' && c <= '9'; }

        void ReplaceName(std::string& line, const std::string& name, const std::string& with)
        {
            for (size_t at = line.find(name); at != std::string::npos; at = line.find(name, at))
            {
                size_t end = at + name.size();
                bool whole = (at == 0 || !WordChar(line[at - 1]) || !WordChar(name.front())) &&
                    (end >= line.size() || !WordChar(line[end]) || !WordChar(name.back()));
                if (!whole)
                {
                    ++at;
                    continue;
                }
                line.replace(at, name.size(), with);
                at += with.size();
            }
        }

        // IPv4 addresses (with or without a port) and Steam IDs
        void HideNumbers(std::string& line)
        {
            for (size_t i = 0; i < line.size();)
            {
                if (!Digit(line[i]) || (i && (WordChar(line[i - 1]) || line[i - 1] == '.')))
                {
                    ++i;
                    continue;
                }
                size_t end = i;
                int dots = 0;
                bool parts = true;
                size_t part = i;
                while (end < line.size() && (Digit(line[end]) || (line[end] == '.' && end + 1 < line.size() && Digit(line[end + 1]))))
                {
                    if (line[end] == '.')
                    {
                        parts = parts && end - part <= 3;
                        ++dots;
                        part = end + 1;
                    }
                    ++end;
                }
                parts = parts && end - part <= 3;
                bool steam = dots == 0 && end - i == 17 && line.compare(i, 4, "7656") == 0;
                if ((dots == 3 && parts) || steam)
                {
                    if (!steam && end + 1 < line.size() && line[end] == ':' && Digit(line[end + 1]))
                        for (++end; end < line.size() && Digit(line[end]);)   // its port
                            ++end;
                    line.replace(i, end - i, "(address)");
                    i += 9;
                }
                else
                    i = end;
            }
        }

        void HideUserFolder(std::string& line)
        {
            for (size_t at = 0; (at = line.find("\\Users\\", at)) != std::string::npos;)
            {
                at += 7;
                size_t end = line.find('\\', at);
                if (end == std::string::npos)
                    end = line.size();
                line.replace(at, end - at, "(user)");
                at += 6;
            }
        }

        SYSTEMTIME LocalTimeOf(uint64_t wallMs)
        {
            ULARGE_INTEGER t;
            t.QuadPart = wallMs * 10000ull + 116444736000000000ull;
            FILETIME utc{t.LowPart, t.HighPart};
            SYSTEMTIME s{}, local{};
            FileTimeToSystemTime(&utc, &s);
            SystemTimeToTzSpecificLocalTime(nullptr, &s, &local);
            return local;
        }

        int64_t TimeOfDay(uint64_t wallMs)
        {
            SYSTEMTIME s = LocalTimeOf(wallMs);
            return ((s.wHour * 60 + s.wMinute) * 60 + s.wSecond) * 1000ll + s.wMilliseconds;
        }

        std::string ErrorText(const char* what)
        {
            DWORD error = GetLastError();
            return std::string(error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL ? "the disk is full" : what) +
                ", error " + std::to_string(error);
        }

        bool WriteWhole(const std::string& path, const std::string& text)
        {
            HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f == INVALID_HANDLE_VALUE)
                return false;
            DWORD wrote = 0;
            bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) && wrote == text.size();
            DWORD error = GetLastError();
            CloseHandle(f);
            SetLastError(error);
            return ok;
        }

        bool CopyLogSpan(const std::string& from, const std::string& to, const MarkInfo& info)
        {
            std::FILE* in = _fsopen(from.c_str(), "rb", _SH_DENYNO);
            if (!in)
                return false;
            std::FILE* out = _fsopen(to.c_str(), "wb", _SH_DENYWR);
            if (!out)
            {
                std::fclose(in);
                return false;
            }
            std::fseek(in, 0, SEEK_END);
            long size = std::ftell(in);
            bool cut = size > kTailBytes;
            std::fseek(in, cut ? size - kTailBytes : 0, SEEK_SET);
            int64_t start = TimeOfDay(info.from), end = TimeOfDay(info.to);
            char line[2048];
            bool inside = false, ok = true, begun = !cut;
            while (std::fgets(line, sizeof(line), in))
            {
                int64_t at = LogLineTime(line);
                if (at >= 0)
                {
                    begun = true;
                    inside = InSpan(at, start, end);
                }
                if (begun && inside)
                    ok = std::fputs(ScrubLine(line, info.names).c_str(), out) >= 0 && ok;
            }
            std::fclose(in);
            return std::fclose(out) == 0 && ok;
        }
    }

    std::string ScrubLine(std::string line, const ScrubNames& names)
    {
        if (size_t at = line.find(" Chat: "); at != std::string::npos && at < 24 &&
            (line.find(" say \"", at) != std::string::npos || line.find(" says \"", at) != std::string::npos))
            return line.substr(0, at) + " Chat: (a line, not kept)" + (line.back() == '\n' ? "\n" : "");
        for (const auto& [name, with] : names)
            if (name.size() >= 2 && name != "Player" && name != with)
                ReplaceName(line, name, with);
        HideNumbers(line);
        HideUserFolder(line);
        return line;
    }

    int64_t LogLineTime(const char* l)
    {
        for (int i = 0; i < 12; ++i)
        {
            bool digit = i != 2 && i != 5 && i != 8;
            if (digit ? !Digit(l[i]) : l[i] != (i == 8 ? '.' : ':'))
                return -1;
        }
        auto two = [&](int i) { return (l[i] - '0') * 10 + (l[i + 1] - '0'); };
        return ((two(0) * 60 + two(3)) * 60 + two(6)) * 1000ll + two(9) * 10 + (l[11] - '0');
    }

    bool InSpan(int64_t time, int64_t from, int64_t to)
    {
        int64_t length = (to - from + kDayMs) % kDayMs, into = (time - from + kDayMs) % kDayMs;
        return into <= length;
    }

    uint64_t WallMs()
    {
        FILETIME f;
        GetSystemTimeAsFileTime(&f);
        return ((static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime) - 116444736000000000ull) / 10000;
    }

    std::string MarkFolderName(const MarkInfo& info)
    {
        SYSTEMTIME s = LocalTimeOf(info.at);
        char name[96];
        std::snprintf(name, sizeof(name), "%04d%02d%02d-%02d%02d%02d-%s-%03u-%08x", s.wYear, s.wMonth, s.wDay, s.wHour,
            s.wMinute, s.wSecond, info.reason.c_str(), info.number, info.id);
        return name;
    }

    std::string JsonText(const std::string& text)
    {
        std::string out = "\"";
        for (unsigned char c : text)
        {
            char hex[8];
            if (c == '"' || c == '\\')
                (out += '\\') += static_cast<char>(c);
            else if (c < 0x20 || c > 0x7E)
            {
                std::snprintf(hex, sizeof(hex), "\\u%04x", c);
                out += hex;
            }
            else
                out += static_cast<char>(c);
        }
        return out + "\"";
    }

    std::string MarkJson(const MarkInfo& m)
    {
        char id[16];
        std::snprintf(id, sizeof(id), "%08x", m.id);
        auto n = [](auto v) { return std::to_string(v); };
        std::string out = "{\n \"id\": \"" + std::string(id) + "\",\n \"number\": " + n(m.number) +
            ",\n \"reason\": " + JsonText(m.reason) + ",\n \"ended\": " + JsonText(m.ended) +
            ",\n \"by\": " + JsonText(m.by) + ",\n \"pc\": " + JsonText(m.role) +
            ",\n \"this_pc_only\": " + (m.alone ? "true" : "false") + ",\n \"at_ms\": " + n(m.at) + ",\n \"from_ms\": " +
            n(m.from) + ",\n \"to_ms\": " + n(m.to) + ",\n \"local_minus_utc_ms\": " +
            n((TimeOfDay(m.at) - static_cast<int64_t>(m.at % kDayMs) + kDayMs + kDayMs / 2) % kDayMs - kDayMs / 2) +
            ",\n \"presses\": [";
        for (size_t i = 0; i < m.presses.size(); ++i)
            out += (i ? ", " : "") + ("{\"by\": " + JsonText(m.presses[i].first)) + ", \"at_ms\": " + n(m.presses[i].second) + "}";
        out += "],\n \"clock\": {\"known\": " + std::string(m.clockKnown ? "true" : "false") + ", \"add_for_host_ms\": " +
            n(m.clockOffsetMs) + ", \"trip_ms\": " + n(m.clockTripMs) + "},\n \"version\": " + JsonText(m.version) +
            ",\n \"protocol\": " + n(m.protocol) + "\n}\n";
        return out;
    }

    std::string WriteMark(const std::string& root, const MarkInfo& info, const std::string& logPath, std::string& why,
        const std::string& rowsFolder)
    {
        CreateDirectoryA(root.c_str(), nullptr);
        std::string folder = root + "\\" + MarkFolderName(info);
        if (!CreateDirectoryA(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        {
            why = ErrorText("couldn't make its folder");
            return "";
        }
        if (!CopyLogSpan(logPath, folder + "\\log.txt", info))
        {
            why = ErrorText("couldn't copy the log");
            return "";
        }
        if (!rowsFolder.empty() && !rec::CopyRows(rowsFolder, folder + "\\rows.jsonl", info))
        {
            why = ErrorText("couldn't copy the details");
            return "";
        }
        // last: a folder with mark.json is a whole mark
        if (!WriteWhole(folder + "\\mark.json", MarkJson(info)))
        {
            why = ErrorText("couldn't write it");
            return "";
        }
        return folder;
    }

    void RemoveMark(const std::string& folder)
    {
        // only the files a mark is made of; anything else someone put there keeps the folder
        for (const char* name : {"\\mark.json", "\\log.txt", "\\rows.jsonl", "\\notes.txt"})
            DeleteFileA((folder + name).c_str());
        RemoveVideo(folder);
        RemoveDirectoryA(folder.c_str());
    }

    size_t PruneAutoMarks(const std::string& root, size_t keep)
    {
        std::vector<std::string> own;
        for (const char* kind : {"sync", "freeze", "crash", "stopped"})
        {
            WIN32_FIND_DATAA found;
            HANDLE h = FindFirstFileA((root + "\\*-" + kind + "-000-*").c_str(), &found);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            do
                if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    !(found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    own.push_back(found.cFileName);
            while (FindNextFileA(h, &found));
            FindClose(h);
        }
        std::sort(own.begin(), own.end());   // their names begin with the time
        size_t gone = own.size() > keep ? own.size() - keep : 0;
        for (size_t i = 0; i < gone; ++i)
            RemoveMark(root + "\\" + own[i]);
        return gone;
    }

    bool AddMarkNote(const std::string& folder, const std::string& who, const std::string& text)
    {
        HANDLE f = CreateFileA((folder + "\\notes.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
            0, nullptr);
        if (f == INVALID_HANDLE_VALUE)
            return false;
        std::string line = who + ": " + text + "\r\n";
        DWORD wrote = 0;
        bool ok = WriteFile(f, line.data(), static_cast<DWORD>(line.size()), &wrote, nullptr) && wrote == line.size();
        CloseHandle(f);
        return ok;
    }

    uint16_t LastMarkNumber(const std::string& root)
    {
        WIN32_FIND_DATAA found;
        HANDLE h = FindFirstFileA((root + "\\*-mark-*").c_str(), &found);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        uint64_t now = WallMs();
        unsigned most = 0;
        do
        {
            uint64_t made = ((static_cast<uint64_t>(found.ftCreationTime.dwHighDateTime) << 32 |
                found.ftCreationTime.dwLowDateTime) - 116444736000000000ull) / 10000;
            const char* at = std::strstr(found.cFileName, "-mark-");
            unsigned number = at ? static_cast<unsigned>(std::strtoul(at + 6, nullptr, 10)) : 0;
            if (number < 10000 && number > most && now - made < 12ull * 3600 * 1000)
                most = number;
        } while (FindNextFileA(h, &found));
        FindClose(h);
        return static_cast<uint16_t>(most);
    }
}
