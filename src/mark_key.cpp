// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "nvse/PluginAPI.h"

#include "mark_key.h"

#include "coop/clock.h"
#include "coop/mark_files.h"
#include "coop/marks.h"
#include "coop/recorder.h"
#include "coop/video.h"
#include "crash.h"
#include "game/game.h"
#include "game/havok.h"
#include "log.h"
#include "recorder_rows.h"
#include "version.h"
#include "video.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <utility>
#include <vector>

#include "plugin.h"

namespace
{
    coop::Marks g_marks;
    std::atomic<int> g_key{0};
    std::atomic<uint32_t> g_labPressAt{0};
    std::mutex g_pressMutex;
    std::vector<uint32_t> g_presses;   // when, in ticks

    constexpr uint32_t kFrozenMs = 10000, kFrozenLoadingMs = 60000;   // a loading screen may stand still a while
    constexpr uint32_t kStuckPressMs = 5000;   // a press the game's loop hasn't taken for this long: it may never
    constexpr size_t kAutoMarksKept = 20;
    void KeepFreeze(uint32_t now, bool pressed);
    void KeepState();

    // The key is watched here and not in the game's loop: that stands still in loading screens and freezes, which are
    // moments worth marking, and the press keeps its own time.
    DWORD WINAPI WatchKey(void*)
    {
        bool was = false, keptFreeze = false;
        uint32_t nextState = 0, nextMemory = 0;
        for (;;)
        {
            Sleep(15);
            uint32_t frozen = FrozenMs();
            if (frozen < 1000)
                keptFreeze = false;
            else if (!keptFreeze && g_key.load())
            {
                bool pressed = false;
                {
                    std::lock_guard lock(g_pressMutex);
                    pressed = !g_presses.empty() && GetTickCount() - g_presses.front() > kStuckPressMs;
                }
                if (pressed || frozen > (game::InLoadingScreen() ? kFrozenLoadingMs : kFrozenMs))
                {
                    keptFreeze = true;
                    KeepFreeze(GetTickCount() - frozen, pressed);
                }
            }
            if (coop::IsDue(GetTickCount(), nextState))
            {
                nextState = GetTickCount() + 1000;
                KeepState();
            }
            if (coop::IsDue(GetTickCount(), nextMemory))
            {
                nextMemory = GetTickCount() + 10000;
                RecordMemory();
            }
            int key = g_key.load();
            // not with Alt or the Windows key: those are other programs' shortcuts (Ctrl and Shift are sneak and run)
            bool down = key && game::KeyDown(key) && !(GetAsyncKeyState(VK_MENU) & 0x8000) &&
                !(GetAsyncKeyState(VK_LWIN) & 0x8000) && !(GetAsyncKeyState(VK_RWIN) & 0x8000) && !game::ChatTyping();
            uint32_t lab = g_labPressAt.load(), now = GetTickCount();
            bool labPress = lab && static_cast<int32_t>(now - lab) >= 0;
            if (labPress)
                g_labPressAt.store(0);
            if ((down && !was) || labPress)
            {
                std::lock_guard lock(g_pressMutex);
                if (g_presses.size() < 16)
                    g_presses.push_back(now);
            }
            was = down;
        }
    }

    std::string FullPath(const char* name)
    {
        char path[MAX_PATH];
        DWORD n = GetFullPathNameA(name, MAX_PATH, path, nullptr);
        return n && n < MAX_PATH ? path : name;
    }

    const std::string& MarksFolder()
    {
        static const std::string s_folder = FullPath("NVCoop-marks");
        return s_folder;
    }

    std::string Label(uint8_t player) { return player == 0 ? "host" : "player " + std::to_string(player); }

    // ---- writing, off the game's thread

    struct Job
    {
        uint32_t id = 0;
        bool note = false;
        bool video = false;      // the mark is written: look for the end of its video
        coop::MarkInfo info;
        std::string who, text, log, rows;
    };
    struct Result { uint32_t id = 0; bool ok = false; std::string why; };
    struct LateVideo { uint32_t at = 0; Job job; };
    constexpr uint32_t kVideoLateMs = coop::kVideoPieceMs + 10000;   // from a mark's end until its last piece is finished, also on a busy PC

    std::mutex g_jobMutex, g_writeMutex;
    std::deque<Job> g_jobs;
    std::vector<Result> g_results;
    std::vector<LateVideo> g_lateVideos;   // under g_jobMutex, as is the next
    std::vector<std::string> g_videoSaid;
    bool g_writing = false;
    std::map<uint32_t, std::string> g_folders;   // under g_writeMutex, as are the notes below
    std::vector<Job> g_earlyNotes;

    void TakeVideo(const Job& job, const std::string& folder)
    {
        std::string said;
        bool whole = KeepMarkVideo(folder, job.info, said);
        std::lock_guard lock(g_jobMutex);
        if (!said.empty())
            g_videoSaid.push_back((job.info.number ? "Mark " + std::to_string(job.info.number) : "The last mark") + " " + said);
        if (whole || job.video || !said.empty() || g_lateVideos.size() >= 16)
            return;
        LateVideo late{GetTickCount() + kVideoLateMs, job};
        late.job.video = true;
        g_lateVideos.push_back(std::move(late));
    }

    void Do(const Job& job)
    {
        std::lock_guard lock(g_writeMutex);
        if (job.video)
        {
            if (auto folder = g_folders.find(job.id); folder != g_folders.end())
                TakeVideo(job, folder->second);
            return;
        }
        if (job.note)
        {
            auto folder = g_folders.find(job.id);
            if (folder == g_folders.end())
            {
                if (g_earlyNotes.size() < 32)
                    g_earlyNotes.push_back(job);
            }
            else if (!coop::AddMarkNote(folder->second, job.who, job.text))
                LOG_WARN("Marks: couldn't write a note (error %lu)", GetLastError());
            return;
        }
        Log::Flush();
        rec::Flush();
        Result result{job.id};
        std::string folder = coop::WriteMark(MarksFolder(), job.info, job.log, result.why, job.rows);
        result.ok = !folder.empty();
        if (result.ok)
        {
            LOG_INFO("Marks: %s %u written to %s", job.info.reason.c_str(), job.info.number, folder.c_str());
            std::string& known = g_folders[job.id];
            if (!known.empty() && known != folder)
            {
                coop::MoveVideo(known, folder);
                coop::RemoveMark(known);   // the same one, written while the game was stuck: this has more
            }
            known = folder;
            TakeVideo(job, folder);
            if (size_t gone = coop::PruneAutoMarks(MarksFolder(), kAutoMarksKept))
                LOG_INFO("Marks: removed the %zu oldest the games made themselves", gone);
            for (const Job& note : g_earlyNotes)
                if (note.id == job.id)
                    coop::AddMarkNote(folder, note.who, note.text);
            std::erase_if(g_earlyNotes, [&](const Job& note) { return note.id == job.id; });
        }
        else
            LOG_WARN("Marks: mark %u not written: %s", job.info.number, result.why.c_str());
        std::lock_guard results(g_jobMutex);
        g_results.push_back(std::move(result));
    }

    DWORD WINAPI WriteJobs(void*)
    {
        for (;;)
        {
            Job job;
            {
                std::lock_guard lock(g_jobMutex);
                if (g_jobs.empty())
                {
                    g_writing = false;
                    return 0;
                }
                job = std::move(g_jobs.front());
                g_jobs.pop_front();
            }
            Do(job);
        }
    }

    void Queue(Job job)
    {
        std::lock_guard lock(g_jobMutex);
        g_jobs.push_back(std::move(job));
        if (g_writing)
            return;
        // a small stack: the game's address space is short
        HANDLE thread = CreateThread(nullptr, 128 * 1024, WriteJobs, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        g_writing = thread != nullptr;
        if (thread)
            CloseHandle(thread);
        else
            LOG_WARN("Marks: couldn't start writing (error %lu); trying again with the next one", GetLastError());
    }

    // ---- the latest of what a mark needs to know, for when the game's thread can't be asked

    std::mutex g_stateMutex;
    coop::MarkInfo g_state;   // the running mark's, or just who and when
    bool g_stateNew = false, g_stateSet = false;
    uint32_t g_freezeId = 0, g_freezeAt = 0;   // kept while the game stood still; the others hear when it goes on

    std::string StatePath() { return RecorderFolder() + "\\state.txt"; }

    void KeepState()
    {
        coop::MarkInfo info;
        {
            std::lock_guard lock(g_stateMutex);
            if (!g_stateNew)
                return;
            g_stateNew = false;
            info = g_state;
        }
        rec::SaveState(StatePath(), info);
    }

    void KeepFreeze(uint32_t at, bool pressed)
    {
        Job job;
        uint64_t wall = coop::WallMs();
        {
            std::lock_guard lock(g_stateMutex);
            if (!g_stateSet)
                return;
            job.info = g_state;
            g_freezeId = std::random_device{}() | 1;
            g_freezeAt = at;
            job.id = job.info.id = g_freezeId;
        }
        job.info.number = 0;
        job.info.reason = "freeze";
        job.info.by = job.info.role;
        job.info.alone = true;
        job.info.at = wall - (GetTickCount() - at);
        job.info.from = job.info.at - coop::kMarkKeepBeforeMs;
        job.info.to = wall;
        job.info.presses.clear();
        if (pressed)
            job.info.presses.push_back({job.info.role, wall});
        job.log = FullPath(Log::FilePath());
        job.rows = RecorderFolder();
        LOG_WARN("Marks: the game stands still%s; keeping the last 3 minutes", pressed ? " and the key was pressed" : "");
        Queue(std::move(job));
    }

    // ---- the game's side

    coop::Marks::Around AroundNow()
    {
        coop::Marks::Around a;
        a.now = GetTickCount();
        a.host = g_coop.GetRole() == coop::Role::Host;
        a.inGame = g_coop.GetRole() != coop::Role::None && g_coop.InGame();
        a.me = a.inGame ? g_coop.MyPlayerId() : 0;
        if (a.inGame)
            for (const auto& [id, remote] : g_coop.Remotes())
                a.others.push_back(id);
        a.nameOf = [](uint8_t id) { return g_coop.NameOf(id); };
        return a;
    }

    coop::MarkInfo InfoFor(const coop::MarkSave& save, const coop::Marks::Around& a)
    {
        uint64_t wall = coop::WallMs();
        auto at = [&](uint32_t tick) { return wall + static_cast<int64_t>(static_cast<int32_t>(tick - a.now)); };
        coop::MarkInfo info;
        info.id = save.id;
        info.number = save.number;
        info.reason = save.reason.empty() ? "mark" : save.reason;
        info.by = Label(save.by);
        info.role = a.inGame ? Label(a.me) : "alone";
        info.alone = save.alone;
        info.at = at(save.at);
        info.from = at(save.from);
        info.to = at(save.to);
        for (const coop::MarkPress& p : save.presses)
            info.presses.push_back({Label(p.player), at(p.at)});
        info.clockKnown = a.host || g_coop.Clock().Known();
        info.clockOffsetMs = a.host ? 0 : g_coop.Clock().OffsetMs();
        info.clockTripMs = a.host ? 0 : g_coop.Clock().TripMs();
        info.version = NVCOOP_MOD_NAME " " NVCOOP_MOD_VERSION;
        info.protocol = net::kProtocolVersion;
        info.names.push_back({g_config.name, Label(a.me)});
        info.names.push_back({g_coop.MyCharactersName(), Label(a.me)});
        if (a.inGame)
        {
            info.names.push_back({g_coop.NameOf(a.me), Label(a.me)});
            for (uint8_t id : a.others)
                info.names.push_back({g_coop.NameOf(id), Label(id)});
        }
        // the log has every name a player went by, and those of players who left
        const auto& seen = g_coop.NamesSeen();
        for (auto n = seen.rbegin(); n != seen.rend(); ++n)
            info.names.push_back({n->second, n->first == coop::Coop::kNoPlayerYet ? "a player" : Label(n->first)});
        // the longest first, so one name inside another doesn't leave the rest of it
        std::stable_sort(info.names.begin(), info.names.end(),
            [](const auto& x, const auto& y) { return x.first.size() > y.first.size(); });
        return info;
    }

    std::string KeyName(int key)
    {
        char name[32] = "";
        return GetKeyNameTextA(static_cast<LONG>(key) << 16, name, sizeof(name)) > 0 ? name : "the chat key";
    }

    void QueueWork(const coop::Marks::Around& a)
    {
        for (const coop::MarkSave& save : g_marks.TakeSaves())
        {
            Job job;
            job.id = save.id;
            job.info = InfoFor(save, a);
            job.log = FullPath(Log::FilePath());
            job.rows = RecorderFolder();
            Queue(std::move(job));
        }
        for (const coop::MarkNote& note : g_marks.TakeNotes())
        {
            std::string number = std::to_string(note.number);
            LOG_INFO("Marks: %s added a note to mark %s (%zu letters)", Label(note.player).c_str(), number.c_str(), note.text.size());
            std::string line = (note.player == a.me ? "Your note on mark " : a.nameOf(note.player) + "'s note on mark ") +
                number + ": " + note.text;
            g_chatHistory.Add(line);
            if (note.player != a.me && g_config.chatPopup)
                g_eventFeed.Add(line, coop::ChatPopupMs(note.text.size()));
            Job job;
            job.id = note.id;
            job.note = true;
            job.who = Label(note.player);
            job.text = note.text;
            Queue(std::move(job));
        }
    }
}

namespace
{
    // The last game crashed or was stopped: what it left becomes a mark, with that game's log.
    void PickUpLeftover()
    {
        std::string log = FullPath(Log::FilePath());
        if (size_t dot = log.rfind('.'); dot != std::string::npos)
            log = log.substr(0, dot) + ".previous" + log.substr(dot);
        Job job;
        if (rec::TakeLeftover(RecorderFolder(), log, job.info))
        {
            if (!job.info.id)
                job.info.id = std::random_device{}() | 1;
            job.id = job.info.id;
            job.log = log;
            job.rows = RecorderFolder();
            LOG_INFO("Marks: the last game ended without closing (%s): keeping its last 3 minutes", job.info.ended.c_str());
            Do(job);
            std::lock_guard lock(g_jobMutex);
            g_results.clear();   // nobody waits for this one
        }
        rec::ClearLeftover(RecorderFolder());
        ForgetVideoPieces();
    }
}

void StartMarkKey()
{
    PickUpLeftover();
    if (rec::Open(RecorderFolder()))
        Log::SetQuietHook([](const char* message) { rec::Row("detail", rec::Fields().Text("text", message)); });
    else
        LOG_WARN("Marks: can't keep the details in %s (error %lu)", RecorderFolder().c_str(), GetLastError());
    g_marks.SetLastNumber(coop::LastMarkNumber(MarksFolder()));
    HANDLE thread = CreateThread(nullptr, 64 * 1024, WatchKey, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread)
        return LOG_WARN("Marks: couldn't watch the key (error %lu)", GetLastError());
    CloseHandle(thread);
}

void UpdateMarks()
{
    static std::mt19937 s_ids{std::random_device{}()};
    static std::deque<std::string> s_notices;
    static uint32_t s_nextNotice = 0;
    g_key.store(g_config.marks ? g_config.markKey : 0);
    coop::Marks::Around a = AroundNow();
    std::vector<uint32_t> presses;
    {
        std::lock_guard lock(g_pressMutex);
        presses.swap(g_presses);
    }
    for (uint32_t at : presses)
    {
        LOG_INFO("Marks: the key was pressed %u ms ago", a.now - at);
        if (!game::InLoadingScreen())
            LOG_INFO("Marks: our own character: %s", game::OwnBody().c_str());
        g_marks.Press(a, a.now - at, s_ids());
        game::PlayPingSound(2);   // where the message isn't seen (some menus), this still says it worked
    }
    uint32_t freezeId = 0, freezeAt = 0;
    {
        std::lock_guard lock(g_stateMutex);
        std::swap(freezeId, g_freezeId);
        freezeAt = g_freezeAt;
    }
    if (freezeId)
        g_marks.Auto(a, "freeze", a.now - freezeAt, freezeId);
    if (g_coop.TakeDesyncStarted() && g_config.marks)
        g_marks.Auto(a, "sync", 0, s_ids());
    for (const net::Mark& m : g_coop.TakeMarkMessages())
        g_marks.Heard(a, m);
    std::vector<Result> results;
    {
        std::lock_guard lock(g_jobMutex);
        results.swap(g_results);
    }
    for (const Result& r : results)
        g_marks.Saved(a, r.id, r.ok, r.why);
    UpdateVideo(a.now);
    std::vector<Job> late;
    std::vector<std::string> said = TakeVideoNotices();
    {
        std::lock_guard lock(g_jobMutex);
        for (LateVideo& v : g_lateVideos)
            if (coop::IsDue(a.now, v.at))
                late.push_back(std::move(v.job));
        std::erase_if(g_lateVideos, [&](const LateVideo& v) { return coop::IsDue(a.now, v.at); });
        said.insert(said.end(), g_videoSaid.begin(), g_videoSaid.end());
        g_videoSaid.clear();
    }
    for (Job& job : late)
        Queue(std::move(job));
    for (std::string& text : said)
    {
        LOG_INFO("Marks: %s", text.c_str());
        g_chatHistory.Add(text);
        if (s_notices.size() < 8)
            s_notices.push_back(std::move(text));
    }
    g_marks.Update(a);
    QueueWork(a);
    for (const net::Mark& m : g_marks.TakeMessages())
        g_coop.SendMark(m);
    for (std::string& text : g_marks.TakeNotices())
    {
        LOG_INFO("Marks: %s", text.c_str());
        g_chatHistory.Add(text);
        if (text.compare(0, 7, "Marked ") == 0 && g_config.chat && a.inGame)
            text += " (" + KeyName(g_config.chatKey) + ": add a note)";
        if (s_notices.size() < 8)
            s_notices.push_back(std::move(text));
    }
    static uint32_t s_nextState = 0;
    static bool s_wasRunning = false;
    if (coop::IsDue(a.now, s_nextState) || s_wasRunning != g_marks.Running())
    {
        s_nextState = a.now + 5000;
        coop::MarkSave save;
        s_wasRunning = g_marks.RunningSoFar(save);
        coop::MarkInfo info = InfoFor(save, a);
        if (!s_wasRunning)
        {
            info.number = 0;
            info.presses.clear();
        }
        std::lock_guard lock(g_stateMutex);
        g_state = std::move(info);
        g_stateNew = g_stateSet = true;
    }
    // in a loading screen the messages wait: nobody would see them
    if (!s_notices.empty() && g_worldLoaded && !g_loadingSave && !game::InLoadingScreen() && coop::IsDue(a.now, s_nextNotice))
    {
        game::Notify(s_notices.front().c_str(), 5);
        s_notices.pop_front();
        s_nextNotice = a.now + 500;
    }
}

void FinishMarks()
{
    coop::Marks::Around a = AroundNow();
    g_marks.EndNow(a);
    std::vector<LateVideo> late;
    {
        std::lock_guard lock(g_jobMutex);
        late.swap(g_lateVideos);
    }
    std::vector<coop::MarkSave> saves = g_marks.TakeSaves();
    EndVideo(!late.empty() || !saves.empty());
    for (const LateVideo& v : late)
        Do(v.job);
    for (const coop::MarkSave& save : saves)
    {
        Job job;
        job.id = save.id;
        job.info = InfoFor(save, a);
        job.log = FullPath(Log::FilePath());
        job.rows = RecorderFolder();
        Do(job);
    }
    // closed as it should be: the next start has nothing to pick up
    Log::SetQuietHook(nullptr);
    rec::Close();
    rec::ClearLeftover(RecorderFolder());
}

uint16_t MarkToNote() { return g_marks.NoteFor(GetTickCount()); }
void NoteMark(const std::string& text) { g_marks.AddNote(AroundNow(), text); }
void SkipMarkNote() { g_marks.SkipNote(); }
void LabMark(uint32_t inMs) { g_labPressAt.store((GetTickCount() + inMs) | 1); }

std::string LabMarks()
{
    std::lock_guard lock(g_writeMutex);
    std::string out = "last=" + std::to_string(g_marks.LastNumber()) + " running=" + (g_marks.Running() ? "1" : "0") +
        " folders=";
    for (const auto& [id, folder] : g_folders)
        out += (out.back() == '=' ? "" : ",") + folder.substr(folder.find_last_of('\\') + 1);
    char menus[128] = "";
    if (game::InMenuMode())
        game::OpenMenus(menus, sizeof(menus));
    return out + " menus=" + menus;
}
