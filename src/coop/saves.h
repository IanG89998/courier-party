// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstdio>
#include <cstdint>
#include <cinttypes>
#include <string>
#include <string_view>

namespace coop
{
    constexpr size_t kMaxSaveName = 100;
    constexpr size_t kMaxSaveHostName = 32;

    inline std::string SaveNameOf(std::string_view file)
    {
        if (file.size() > 4 && (file.substr(file.size() - 4) == ".fos" || file.substr(file.size() - 4) == ".FOS"))
            file.remove_suffix(4);
        if (file.empty() || file.size() > kMaxSaveName || file.find("..") != std::string_view::npos)
            return "";
        for (char c : file)
        {
            bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ||
                c == '-' || c == '_' || c == '.' || c == ',' || c == '(' || c == ')' || c == '\'';
            if (!plain)
                return "";
        }
        if (file.front() == ' ' || file.front() == '.' || file.back() == ' ' || file.back() == '.')
            return "";
        return std::string(file);
    }

    inline std::string PlainName(std::string_view name, const char* otherwise)
    {
        std::string who;
        for (char c : name)
            if (((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' ||
                    c == '_') && who.size() < kMaxSaveHostName)
                who += c;
        while (!who.empty() && who.back() == ' ')
            who.pop_back();
        while (!who.empty() && who.front() == ' ')
            who.erase(who.begin());
        return who.empty() ? otherwise : who;
    }

    inline std::string LinkedSavePrefix(std::string_view host) { return "Co-op - " + PlainName(host, "Host") + " - "; }

    // whole seconds between two file times (100 ns units), 0 when the first is the later one
    inline uint32_t SecondsSince(uint64_t written, uint64_t now)
    {
        uint64_t s = now > written ? (now - written) / 10000000ull : 0;
        return s < net::kNoSaveAge ? static_cast<uint32_t>(s) : net::kNoSaveAge - 1;
    }

    // A friend's save is written just after the host's it goes with: one that's older is from an earlier time the host
    // saved under that name. Ages not known say nothing.
    constexpr uint32_t kSaveAgeSlack = 5;
    inline bool OlderSave(uint32_t ours, uint32_t hosts)
    {
        return ours != net::kNoSaveAge && hosts != net::kNoSaveAge && ours > hosts && ours - hosts > kSaveAgeSlack;
    }

    inline std::string LinkedSaveName(std::string_view host, std::string_view hostSave)
    {
        std::string save = SaveNameOf(hostSave);
        return save.empty() ? "" : LinkedSavePrefix(host) + save;
    }

    // Something the mod keeps about a save, as a line of its own file. <written> is when the save was made. The game puts
    // the file in place only a moment after it says so, so the file's own time is near that, not the same.
    struct SaveNote
    {
        std::string save;
        uint64_t written = 0;   // as file times: 100 ns each
        std::string text;

        // A file of that name written at another time isn't the save meant.
        bool IsOf(uint64_t fileTime) const
        {
            constexpr uint64_t kSecond = 10000000;
            return fileTime && fileTime + 5 * kSecond >= written && fileTime <= written + 60 * kSecond;
        }
    };
    inline std::string ToLine(const SaveNote& n)
    {
        char written[20];
        std::snprintf(written, sizeof(written), "%" PRIX64, n.written);
        return written + ("\t" + n.save) + "\t" + n.text;
    }
    inline bool FromLine(const std::string& line, SaveNote& out)
    {
        size_t name = line.find('\t'), text = name == std::string::npos ? name : line.find('\t', name + 1);
        if (text == std::string::npos || std::sscanf(line.c_str(), "%" SCNx64, &out.written) != 1)
            return false;
        out.save = line.substr(name + 1, text - name - 1);
        out.text = line.substr(text + 1);
        return !out.save.empty() && SaveNameOf(out.save) == out.save && !out.text.empty();
    }

    inline std::string SaveForFriend(std::string_view friendName, std::string_view when)
    {
        return SaveNameOf("Co-op " + PlainName(friendName, "Friend") + " " + std::string(when));
    }

    inline std::string HostSaveOf(std::string_view host, std::string_view friendSave)
    {
        std::string name = SaveNameOf(friendSave), prefix = LinkedSavePrefix(host);
        if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0)
            return "";
        return SaveNameOf(name.substr(prefix.size()));
    }

    inline bool IsAutosave(std::string_view save)
    {
        constexpr std::string_view kAuto = "autosave";
        if (save.size() < kAuto.size())
            return false;
        for (size_t i = 0; i < kAuto.size(); ++i)
            if ((save[i] | 0x20) != kAuto[i])
                return false;
        return true;
    }
}
