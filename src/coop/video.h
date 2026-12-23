// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The picture of the game's window, kept with a mark. A program of its own (src/video/main.cpp, NVCoopVideo.exe) records
// it in short pieces; this is what the mod and that program agree on. Windows only, no game code.
namespace coop
{
    constexpr uint32_t kVideoWidth = 1280, kVideoHeight = 720, kVideoFps = 30, kVideoBits = 4'000'000;
    constexpr uint32_t kVideoPieceMs = 10 * 1000;
    // a mark takes 3 minutes back and is written 20 s after the press, and its last piece is there up to 20 s after that
    constexpr uint32_t kVideoKeepMs = 240 * 1000;
    constexpr uint64_t kVideoLeastFree = 10ull << 30;    // the drive's free space below which nothing is recorded
    constexpr uint64_t kVideoMostKept = 5ull << 30;      // of all marks together

    enum class VideoState : int32_t { Starting, Recording, Stopped };
    enum class VideoStop : int32_t { None, Asked, GameGone, Crashed, LowDisk, NoEncoder, NoCapture, Behind, WindowGone, Failed };

    // Shared memory named VideoName(the game's process ID); 32-bit fields only, since the game is a 32-bit program and
    // the recorder a 64-bit one. The mod makes it and sets the first three.
    struct VideoShared
    {
        int32_t size;       // sizeof(VideoShared), so programs of two versions don't work together
        volatile long stop;      // finish the piece and close
        volatile long crashed;   // the same: the game goes no further, so nothing older may be thrown away
        volatile long state;     // VideoState
        volatile long why;       // VideoStop
        volatile long error;     // an HRESULT with NoEncoder, NoCapture and Failed
        volatile long pieces, frames, skipped, width, height;
    };
    static_assert(sizeof(VideoShared) == 44);

    std::string VideoName(uint32_t gameProcess);
    // What the screen says when recording ended by itself; "" when it was meant to.
    std::string VideoStopText(VideoStop why);

    // A piece's file name says when it starts (this PC's clock, ms since 1970) and how long it is.
    struct VideoPiece { uint64_t start = 0; uint32_t length = 0; };
    std::string VideoPieceName(const VideoPiece& piece);
    bool ParseVideoPiece(const std::string& name, VideoPiece& out);
    bool Overlaps(const VideoPiece& piece, uint64_t from, uint64_t to);

    // The picture inside a frame of the wanted size: never bigger than the window, even numbers, the same shape.
    struct VideoSize { uint32_t width = 0, height = 0; };
    VideoSize FitVideo(uint32_t width, uint32_t height, uint32_t most = kVideoWidth, uint32_t mostHigh = kVideoHeight);

    // Puts the pieces of from..to into <mark's folder>\video: a second name for the same file, so it takes no time and no
    // more space, or a copy where the drive can't do that. Pieces already there are left. False: some couldn't be put there.
    bool KeepVideo(const std::string& pieces, const std::string& mark, uint64_t from, uint64_t to, size_t& kept);
    void MoveVideo(const std::string& fromMark, const std::string& toMark);
    void RemoveVideo(const std::string& mark);
    uint64_t KeptVideoBytes(const std::string& marks);
    size_t PruneVideoPieces(const std::string& pieces, uint64_t before);
}
