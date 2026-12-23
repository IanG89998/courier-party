// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "coop/video.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <windows.h>

namespace coop
{
    namespace
    {
        template <class F>
        void EachPiece(const std::string& folder, F f)
        {
            WIN32_FIND_DATAA found;
            HANDLE h = FindFirstFileA((folder + "\\*.mp4").c_str(), &found);
            if (h == INVALID_HANDLE_VALUE)
                return;
            VideoPiece piece;
            do
                if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && ParseVideoPiece(found.cFileName, piece))
                    f(std::string(found.cFileName), piece,
                        static_cast<uint64_t>(found.nFileSizeHigh) << 32 | found.nFileSizeLow);
            while (FindNextFileA(h, &found));
            FindClose(h);
        }
    }

    std::string VideoName(uint32_t gameProcess) { return "Local\\NVCoopVideo-" + std::to_string(gameProcess); }

    std::string VideoStopText(VideoStop why)
    {
        switch (why)
        {
        case VideoStop::LowDisk: return "The game's picture isn't recorded any more: less than 10 GB is free on this drive";
        case VideoStop::NoEncoder: return "The game's picture can't be recorded: this graphics card has no video encoder for it";
        case VideoStop::NoCapture: return "The game's picture can't be recorded: Windows doesn't allow it here";
        case VideoStop::Behind: return "The game's picture isn't recorded any more: this PC couldn't keep up";
        case VideoStop::WindowGone:
        case VideoStop::Failed: return "The game's picture isn't recorded any more: the recorder failed";
        default: return "";
        }
    }

    std::string VideoPieceName(const VideoPiece& piece)
    {
        return std::to_string(piece.start) + "-" + std::to_string(piece.length) + ".mp4";
    }

    bool ParseVideoPiece(const std::string& name, VideoPiece& out)
    {
        size_t dash = name.find('-'), dot = name.find('.');
        if (dash != 13 || dot == std::string::npos || dot <= dash + 1 || dot > dash + 9 || name.substr(dot) != ".mp4")
            return false;
        for (size_t i = 0; i < dot; ++i)
            if (i != dash && (name[i] < '0' || name[i] > '9'))
                return false;
        out.start = std::strtoull(name.c_str(), nullptr, 10);
        out.length = std::strtoul(name.c_str() + dash + 1, nullptr, 10);
        return true;
    }

    bool Overlaps(const VideoPiece& piece, uint64_t from, uint64_t to)
    {
        return piece.start <= to && piece.start + piece.length >= from;
    }

    VideoSize FitVideo(uint32_t width, uint32_t height, uint32_t most, uint32_t mostHigh)
    {
        if (!width || !height)
            return {};
        double scale = std::min({1.0, static_cast<double>(most) / width, static_cast<double>(mostHigh) / height});
        auto even = [&](uint32_t v) { return std::max(2u, static_cast<uint32_t>(v * scale + 0.5) & ~1u); };
        return {even(width), even(height)};
    }

    bool KeepVideo(const std::string& pieces, const std::string& mark, uint64_t from, uint64_t to, size_t& kept)
    {
        kept = 0;
        bool ok = true;
        std::string folder = mark + "\\video";
        EachPiece(pieces, [&](const std::string& name, const VideoPiece& piece, uint64_t) {
            if (!Overlaps(piece, from, to))
                return;
            CreateDirectoryA(folder.c_str(), nullptr);
            std::string there = folder + "\\" + name, here = pieces + "\\" + name;
            if (CreateHardLinkA(there.c_str(), here.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS ||
                CopyFileA(here.c_str(), there.c_str(), TRUE) || GetLastError() == ERROR_FILE_EXISTS)
                ++kept;
            else
                ok = false;
        });
        return ok;
    }

    void MoveVideo(const std::string& fromMark, const std::string& toMark)
    {
        EachPiece(fromMark + "\\video", [&](const std::string& name, const VideoPiece&, uint64_t) {
            CreateDirectoryA((toMark + "\\video").c_str(), nullptr);
            MoveFileA((fromMark + "\\video\\" + name).c_str(), (toMark + "\\video\\" + name).c_str());
        });
    }

    void RemoveVideo(const std::string& mark)
    {
        std::string folder = mark + "\\video";
        EachPiece(folder, [&](const std::string& name, const VideoPiece&, uint64_t) {
            DeleteFileA((folder + "\\" + name).c_str());
        });
        RemoveDirectoryA(folder.c_str());
    }

    uint64_t KeptVideoBytes(const std::string& marks)
    {
        uint64_t bytes = 0;
        WIN32_FIND_DATAA found;
        HANDLE h = FindFirstFileA((marks + "\\*").c_str(), &found);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        do
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && found.cFileName[0] != '.')
                EachPiece(marks + "\\" + found.cFileName + "\\video",
                    [&](const std::string&, const VideoPiece&, uint64_t size) { bytes += size; });
        while (FindNextFileA(h, &found));
        FindClose(h);
        return bytes;
    }

    size_t PruneVideoPieces(const std::string& pieces, uint64_t before)
    {
        size_t gone = 0;
        EachPiece(pieces, [&](const std::string& name, const VideoPiece& piece, uint64_t) {
            if (piece.start + piece.length < before)
                gone += DeleteFileA((pieces + "\\" + name).c_str()) != 0;
        });
        return gone;
    }
}
