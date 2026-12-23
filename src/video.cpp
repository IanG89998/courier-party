// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "nvse/PluginAPI.h"

#include "video.h"

#include "coop/clock.h"
#include "coop/video.h"
#include "log.h"

#include <cstdlib>
#include <utility>

#include "plugin.h"

namespace
{
    constexpr int kVideoQuestion = 1;

    HANDLE g_memory = nullptr, g_recorder = nullptr;
    coop::VideoShared* g_shared = nullptr;   // never unmapped: the crash handler may look at any time
    DWORD g_recorderId = 0;
    bool g_said = false, g_gaveUp = false;
    unsigned g_leastFreeGb = static_cast<unsigned>(coop::kVideoLeastFree >> 30);
    std::vector<std::string> g_notices;

    std::string PiecesFolder()
    {
        static const std::string s_folder = [] {
            char path[MAX_PATH];
            DWORD n = GetFullPathNameA("NVCoop-video", MAX_PATH, path, nullptr);
            return std::string(n && n < MAX_PATH ? path : "NVCoop-video");
        }();
        return s_folder;
    }

    std::string RecorderPath() { return PluginFolder() + "NVCoopVideo.exe"; }
    bool HaveRecorder() { return GetFileAttributesA(RecorderPath().c_str()) != INVALID_FILE_ATTRIBUTES; }

    BOOL CALLBACK Biggest(HWND window, LPARAM found)
    {
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        RECT r;
        if (process != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) ||
            !GetWindowRect(window, &r))
            return TRUE;
        auto& best = *reinterpret_cast<std::pair<HWND, LONG>*>(found);
        LONG area = (r.right - r.left) * (r.bottom - r.top);
        if (area > best.second)
            best = {window, area};
        return TRUE;
    }

    void GiveUp(const std::string& text)
    {
        g_gaveUp = true;
        if (!text.empty())
            g_notices.push_back(text);
    }

    void Start()
    {
        g_said = false;
        std::pair<HWND, LONG> window{};
        EnumWindows(Biggest, reinterpret_cast<LPARAM>(&window));
        if (!window.first)
            return;   // looked for again soon
        if (!HaveRecorder())
        {
            LOG_WARN("Video: no NVCoopVideo.exe beside the mod");
            return GiveUp("The game's picture can't be recorded: NVCoopVideo.exe is missing from the mod");
        }
#ifdef NVCOOP_LAB
        // Windows refuses to capture a window that never takes the front, as a test copy's is, unless it is an app's
        if (LONG ex = GetWindowLongA(window.first, GWL_EXSTYLE); (ex & WS_EX_NOACTIVATE) && !(ex & WS_EX_APPWINDOW))
            SetWindowLongA(window.first, GWL_EXSTYLE, ex | WS_EX_APPWINDOW);
#endif
        if (!g_shared)
        {
            g_memory = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(coop::VideoShared),
                coop::VideoName(GetCurrentProcessId()).c_str());
            void* view = g_memory ? MapViewOfFile(g_memory, FILE_MAP_WRITE, 0, 0, sizeof(coop::VideoShared)) : nullptr;
            if (!view)
            {
                LOG_WARN("Video: no shared memory (error %lu)", GetLastError());
                return GiveUp(coop::VideoStopText(coop::VideoStop::Failed));
            }
            g_shared = static_cast<coop::VideoShared*>(view);
        }
        *g_shared = coop::VideoShared{};
        g_shared->size = sizeof(coop::VideoShared);
        std::string line = "\"" + RecorderPath() + "\" " + std::to_string(GetCurrentProcessId()) + " " +
            std::to_string(reinterpret_cast<uintptr_t>(window.first)) + " \"" + PiecesFolder() + "\" " +
            std::to_string(g_leastFreeGb);
        STARTUPINFOA how{sizeof(how)};
        PROCESS_INFORMATION made{};
        if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | NORMAL_PRIORITY_CLASS,
                nullptr, nullptr, &how, &made))
        {
            LOG_WARN("Video: NVCoopVideo.exe didn't start (error %lu)", GetLastError());
            return GiveUp(coop::VideoStopText(coop::VideoStop::Failed));
        }
        CloseHandle(made.hThread);
        g_recorder = made.hProcess;
        g_recorderId = made.dwProcessId;
        LOG_INFO("Video: recording this game's window (process %lu)", made.dwProcessId);
    }

    void Watch()
    {
        auto why = static_cast<coop::VideoStop>(g_shared->why);
        bool stopped = g_shared->state == static_cast<long>(coop::VideoState::Stopped);
        bool gone = WaitForSingleObject(g_recorder, 0) == WAIT_OBJECT_0;
        if ((stopped || gone) && !g_said)
        {
            g_said = true;
            LOG_INFO("Video: stopped (reason %d, error %08lX): %ld pieces, %ld pictures of %ld x %ld, %ld left out",
                static_cast<int>(why), g_shared->error, g_shared->pieces, g_shared->frames, g_shared->width,
                g_shared->height, g_shared->skipped);
            if (!stopped)
                why = coop::VideoStop::Failed;   // it went away without a word
            if (std::string text = coop::VideoStopText(why); !text.empty())
            {
                LOG_WARN("Video: %s", text.c_str());
                GiveUp(text);
            }
        }
        if (gone)
        {
            CloseHandle(g_recorder);
            g_recorder = nullptr;
        }
    }

    void AskOnce()
    {
        static bool s_asked = false;
#ifdef NVCOOP_LAB
        if (g_config.labChannel)
            return;   // nobody is there to answer
#endif
        if (!s_asked)
        {
            if (g_config.videoAsked || !g_config.marks || g_worldLoaded || !game::MainMenuMade() || game::QuestionOpen() ||
                !HaveRecorder())
                return;
            s_asked = game::AskYesNo("Record the game's picture for marked moments?\n\nWhile you play co-op, this PC keeps the "
                "last minutes of the game's window as video, without sound. Marking a moment keeps its video. Chat on the "
                "screen and players' names will be in it.\n\nThe video stays on this PC and is sent to nobody. You can "
                "change this in the mod's settings, under Mark This.", kVideoQuestion);
            return;
        }
        if (g_config.videoAsked)
            return;
        int answer = game::TakeAnswer(kVideoQuestion);
        if (answer != 0 && answer != 1)
            return;
        g_config.SaveVideo(PlayerSettingsPath(), answer == 1);
        LOG_INFO("Video: recording the game's window turned %s", answer == 1 ? "on" : "off");
    }
}

void UpdateVideo(uint32_t now)
{
    static uint32_t s_next = 0;
    static bool s_on = false;
    if (!coop::IsDue(now, s_next))
        return;
    s_next = now + 500;
    AskOnce();
    bool on = g_config.marks && g_config.video;
    if (on != s_on)
        g_gaveUp = false;   // turned off and on again: another try
    s_on = on;
    if (g_recorder)
        Watch();
    bool want = on && !g_gaveUp && g_coop.GetRole() != coop::Role::None && g_coop.InGame();
    if (g_recorder && !want && !g_shared->stop)
        InterlockedExchange(&g_shared->stop, 1);
    else if (!g_recorder && want && g_worldLoaded)
        Start();
    game::ShowRecordingSign(g_recorder && g_shared->state == static_cast<long>(coop::VideoState::Recording));
}

void VideoGameCrashed()
{
    if (g_shared)
        InterlockedExchange(&g_shared->crashed, 1);
}

void EndVideo(bool waitForPiece)
{
    if (!g_recorder)
        return;
    InterlockedExchange(&g_shared->stop, 1);
    if (waitForPiece)
        WaitForSingleObject(g_recorder, 3000);
}

void ForgetVideoPieces()
{
    if (size_t gone = coop::PruneVideoPieces(PiecesFolder(), ~0ull))
        LOG_INFO("Video: removed %zu pieces of an earlier game that no mark has", gone);
}

bool KeepMarkVideo(const std::string& folder, const coop::MarkInfo& info, std::string& said)
{
    if (uint64_t kept = coop::KeptVideoBytes(folder.substr(0, folder.find_last_of('\\'))); kept >= coop::kVideoMostKept)
    {
        if (g_config.video && g_config.marks)
            said = "has no video: 5 GB of video is kept already. Delete old folders in NVCoop-marks to make room";
        return true;
    }
    size_t kept = 0;
    if (!coop::KeepVideo(PiecesFolder(), folder, info.from, info.to, kept))
        said = "is missing some of its video: it couldn't be written";
    if (kept)
        LOG_INFO("Video: %zu pieces are with the mark", kept);
    // the clock of the pieces and of the marks is the same one
    return !g_shared || g_shared->state != static_cast<long>(coop::VideoState::Recording);
}

std::vector<std::string> TakeVideoNotices() { return std::exchange(g_notices, {}); }

std::string LabVideo(const std::string& what)
{
    if (what == "on" || what == "off")
        g_config.video = what == "on";
    else if (what.compare(0, 10, "leastfree ") == 0)
        g_leastFreeGb = std::strtoul(what.c_str() + 10, nullptr, 10);
    const coop::VideoShared none{};
    const coop::VideoShared& s = g_shared ? *g_shared : none;
    return "running=" + std::to_string(g_recorder != nullptr) + " process=" + std::to_string(g_recorderId) + " state=" +
        std::to_string(s.state) + " why=" + std::to_string(s.why) + " error=" + std::to_string(s.error) + " pieces=" +
        std::to_string(s.pieces) + " frames=" + std::to_string(s.frames) + " skipped=" + std::to_string(s.skipped) +
        " width=" + std::to_string(s.width) + " height=" + std::to_string(s.height);
}
