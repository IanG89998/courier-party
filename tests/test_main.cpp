// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "coop/empty_caller.h"
#include "coop/coop.h"
#include "coop/mark_files.h"
#include "coop/marks.h"
#include "coop/recorder.h"
#include "coop/video.h"
#include "coop/shared_clock.h"
#include "log.h"
#include "game/bounded_turn.h"
#include "game/hook_code.h"
#include "coop/objects.h"
#include "coop/activator_uses.h"
#include "coop/box_answers.h"
#include "coop/host_npcs.h"
#include "coop/trigger_quests.h"
#include "coop/player_sets.h"
#include "coop/locks.h"
#include "coop/greetings.h"
#include "coop/copy_kill.h"
#include "coop/held_spot.h"
#include "coop/kept_off.h"
#include "coop/copy_revive.h"
#include "coop/parked_actors.h"
#include "coop/levelled_roll.h"
#include "coop/attack_versions.h"
#include "coop/balance.h"
#include "coop/shop_chests.h"
#include "coop/game_mode.h"
#include "coop/frame_parts.h"
#include "coop/threat.h"
#include "coop/reinforcements.h"
#include "coop/voice.h"
#include "coop/progress.h"
#include "coop/quests.h"
#include "coop/fort_boat.h"
#include "coop/surgery.h"
#include "coop/scripted_holds.h"
#include "coop/sha256.h"
#include "coop/shot_counter.h"
#include "coop/vats_feel.h"
#include "coop/face_tone.h"
#include "coop/clock.h"
#include "coop/floor_check.h"
#include "coop/steer.h"
#include "coop/trail.h"
#include "coop/chat_history.h"
#include "coop/talk_log.h"
#include "coop/rtm_ini.h"
#include "coop/ui_xml.h"
#include "coop/health_bar.h"
#include "coop/call_scan.h"
#include "coop/friend_murders.h"
#include "coop/disguise.h"
#include "coop/video_room.h"
#include "config.h"
#include "coop/item_stacks.h"
#include "coop/gear_lockers.h"
#include "coop/player_scenes.h"
#include "coop/searches.h"
#include "coop/saves.h"
#include "coop/replayed_lines.h"
#include "coop/given_rounds.h"
#include "coop/inventory_gate.h"
#include "coop/item_screen.h"
#include "coop/holds.h"
#include "coop/container_guard.h"
#include "coop/leftover_copies.h"
#include "coop/far_area.h"
#include "coop/list_shrink.h"
#include "coop/other_worlds.h"
#include "coop/npc_share.h"
#include "coop/doctors.h"
#include "coop/bodyguards.h"
#include "coop/group_fights.h"
#include "coop/implants.h"
#include "coop/line_answers.h"
#include "coop/party_items.h"
#include "coop/party_perks.h"
#include "dev/inspect_text.h"
#include "dev/lab_channel.h"
#include "dev/lab_rows.h"
#include "dll_names.h"
#include "net/fake_lag.h"
#include "net/protocol.h"
#include "net/steam_session.h"

#include <cmath>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <stdlib.h>
#endif
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <string>
#include <chrono>
#include <algorithm>
#include <thread>
#include <atomic>
#include <set>
#include <deque>
#include <limits>
#include <map>
#include <tuple>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include <windows.h>

namespace
{
    int g_failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { std::printf("  FAILED line %d: %s\n", __LINE__, #cond); ++g_failures; } } while (0)

    struct Test { const char* name; std::function<void()> run; };
    std::vector<Test>& Tests() { static std::vector<Test> t; return t; }
    struct Register { Register(const char* n, std::function<void()> f) { Tests().push_back({n, f}); } };
#define TEST(name) static void name(); static Register reg_##name(#name, name); static void name()

    using namespace net;

    bool RunUntil(std::vector<coop::Coop*> sides, const std::function<bool()>& done, int maxMs = 3000)
    {
        for (int i = 0; i < maxMs / 10; ++i)
        {
            for (auto* s : sides)
                s->Update();
            if (done())
                return true;
            Sleep(10);
        }
        return false;
    }

    uint16_t TestPort()
    {
        const uint16_t port = static_cast<uint16_t>(20000 + GetCurrentProcessId() % 20000);
        return port == 27960 ? 27961 : port;
    }
    const uint16_t kTestPort = TestPort();

    // The rows this process owns in one of Windows' socket tables.
    template <typename Table, typename Row, typename Get>
    std::vector<Row> OwnSockets(Get get)
    {
        std::vector<Row> out;
        std::vector<uint64_t> buffer(8192);
        DWORD bytes = 0, result = 0;
        for (int i = 0; i < 5; ++i)
        {
            bytes = static_cast<DWORD>(buffer.size() * sizeof(uint64_t));
            result = get(buffer.data(), &bytes);
            if (result != ERROR_INSUFFICIENT_BUFFER)
                break;
            buffer.resize(bytes / sizeof(uint64_t) + 1024);
        }
        if (result != NO_ERROR)
        {
            std::printf("  FAILED: can't read the socket table (error %lu)\n", result);
            ++g_failures;
            return out;
        }
        const Table* table = reinterpret_cast<const Table*>(buffer.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i)
            if (table->table[i].dwOwningPid == GetCurrentProcessId())
                out.push_back(table->table[i]);
        return out;
    }

    // A socket open to other PCs brings up a Windows Firewall question for every new build of the tests, on top of
    // whatever the PC is being used for. Fills in the ones on 127.0.0.1 and the ones that aren't.
    void SortSockets(std::set<std::string>& loopback, std::set<std::string>& open)
    {
        auto v4 = [&](const char* kind, DWORD address, DWORD port) {
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &address, ip, sizeof(ip));
            (address == htonl(INADDR_LOOPBACK) ? loopback : open).insert(std::string(kind) + " " + ip + ":" +
                std::to_string(ntohs(static_cast<u_short>(port))));
        };
        auto v6 = [&](const char* kind, const UCHAR* address, DWORD port) {
            char ip[INET6_ADDRSTRLEN] = {};
            inet_ntop(AF_INET6, address, ip, sizeof(ip));
            open.insert(std::string(kind) + " [" + ip + "]:" + std::to_string(ntohs(static_cast<u_short>(port))));
        };
        for (auto& r : OwnSockets<MIB_UDPTABLE_OWNER_PID, MIB_UDPROW_OWNER_PID>([](void* b, DWORD* n) {
                 return GetExtendedUdpTable(b, n, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0); }))
            v4("UDP", r.dwLocalAddr, r.dwLocalPort);
        for (auto& r : OwnSockets<MIB_UDP6TABLE_OWNER_PID, MIB_UDP6ROW_OWNER_PID>([](void* b, DWORD* n) {
                 return GetExtendedUdpTable(b, n, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0); }))
            v6("UDP", r.ucLocalAddr, r.dwLocalPort);
        for (auto& r : OwnSockets<MIB_TCPTABLE_OWNER_PID, MIB_TCPROW_OWNER_PID>([](void* b, DWORD* n) {
                 return GetExtendedTcpTable(b, n, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0); }))
            v4("TCP", r.dwLocalAddr, r.dwLocalPort);
        for (auto& r : OwnSockets<MIB_TCP6TABLE_OWNER_PID, MIB_TCP6ROW_OWNER_PID>([](void* b, DWORD* n) {
                 return GetExtendedTcpTable(b, n, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_LISTENER, 0); }))
            v6("TCP", r.ucLocalAddr, r.dwLocalPort);
    }

    // Looks at the sockets again and again while the tests run, so a new test that opens one to other PCs fails too.
    class SocketWatch
    {
    public:
        SocketWatch() : m_thread([this] {
            while (!m_stop)
            {
                {
                    std::lock_guard lock(m_mutex);
                    SortSockets(m_loopback, m_open);
                }
                Sleep(20);
            }
        }) {}
        ~SocketWatch() { Stop(); }
        void Stop()
        {
            m_stop = true;
            if (m_thread.joinable())
                m_thread.join();
        }
        size_t OnLoopback() { std::lock_guard lock(m_mutex); return m_loopback.size(); }
        std::set<std::string> TakeOpen()
        {
            std::lock_guard lock(m_mutex);
            return std::exchange(m_open, {});
        }

    private:
        std::mutex m_mutex;
        std::set<std::string> m_loopback, m_open;
        std::atomic<bool> m_stop{false};
        std::thread m_thread;
    };
}

TEST(a_bounded_turn_never_waits_for_good)
{
    game::BoundedTurn turn(50);
    CHECK(turn.Take() && turn.Take());   // the same thread twice
    turn.Give();
    turn.Give();

    // The freeze it is there for: the reader has the turn and waits for a lock of the game's, whose holder wants the turn
    std::timed_mutex games;
    std::atomic<bool> gamesHeld{false}, turnHeld{false}, readerGotIt{false};
    int without = 0;
    ULONGLONG start = GetTickCount64(), changed = 0;
    std::thread reader([&] {
        while (!gamesHeld)
            Sleep(1);
        bool mine = turn.Take();
        turnHeld = true;
        readerGotIt = games.try_lock_for(std::chrono::seconds(20));
        if (readerGotIt)
            games.unlock();
        if (mine)
            turn.Give();
    });
    games.lock();
    gamesHeld = true;
    while (!turnHeld)
        Sleep(1);
    for (int i = 0; i < 200; ++i)   // a cell's bodies, one after the other: one wait, not two hundred
        if (turn.Take())
            turn.Give();
        else
            ++without;
    changed = GetTickCount64() - start;
    games.unlock();
    reader.join();
    CHECK(readerGotIt && without == 200 && turn.GaveUp() == 200);
#ifdef NVCOOP_LAB
    CHECK(turn.Taken() == 203 && turn.Waited() == 200);
#endif
    CHECK(changed < 2000);

    // The next hold is waited for again
    std::atomic<bool> held{false};
    bool nextGotIt = false;
    std::thread next([&] { nextGotIt = turn.Take(); held = true; Sleep(10); if (nextGotIt) turn.Give(); });
    while (!held)
        Sleep(1);
    CHECK(turn.Take());
    turn.Give();
    next.join();
    CHECK(nextGotIt && turn.GaveUp() == 200);

    // While nobody has to give up, only one thread at a time is in
    game::BoundedTurn calm(10000);
    int inside = 0, most = 0, times = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < 2000; ++i)
                if (calm.Take())
                {
                    most = (std::max)(most, ++inside);
                    ++times;
                    --inside;
                    calm.Give();
                }
        });
    for (std::thread& t : threads)
        t.join();
    CHECK(most == 1 && times == 8000 && calm.GaveUp() == 0);
}

TEST(test_sockets_are_on_this_pc_only)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    std::set<std::string> loopback, open;
    SortSockets(loopback, open);
    CHECK(loopback.size() == 2);
    CHECK(loopback.count("UDP 127.0.0.1:" + std::to_string(kTestPort)) == 1);
    CHECK(open.empty());
}

TEST(death_load_holds_our_world_work)
{
    CHECK(coop::DeathLoadMayCome(1) && coop::DeathLoadMayCome(2));
    CHECK(!coop::DeathLoadMayCome(0));
    CHECK(!coop::DeathLoadMayCome(3) && !coop::DeathLoadMayCome(6));
    CHECK(!coop::DeathLoadMayCome(-1));
}

TEST(hello_round_trip)
{
    Bytes b = Encode(Hello{kProtocolVersion, "Courier"});
    Reader r(b);
    MsgType t;
    Hello h;
    CHECK(r.Type(t) && t == MsgType::Hello);
    CHECK(Decode(r, h));
    CHECK(h.version == kProtocolVersion && h.name == "Courier");
}

namespace
{
    bool PlayerCommandSurvives(PlayerCommandKind kind, uint8_t flags)
    {
        PlayerCommand c;
        c.kind = kind;
        c.form = 0x1234;
        c.ref = 0x5678;
        c.flags = flags;
        Bytes b = Encode(c);
        Reader r(b);
        MsgType t;
        PlayerCommand d;
        return r.Type(t) && t == MsgType::PlayerCommand && Decode(r, d) && d.kind == kind && d.flags == flags;
    }
}

TEST(player_command_flags_per_kind)
{
    for (int k = 1; k <= static_cast<int>(PlayerCommandKind::Last); ++k)
    {
        auto kind = static_cast<PlayerCommandKind>(k);
        uint8_t allowed = PlayerCommandFlagsAllowed(kind);
        CHECK(PlayerCommandSurvives(kind, 0));
        CHECK(PlayerCommandSurvives(kind, allowed));
        for (int bit = 0; bit < 8; ++bit)
        {
            uint8_t flags = static_cast<uint8_t>(1 << bit);
            CHECK(PlayerCommandSurvives(kind, flags) == ((allowed & flags) != 0));
        }
        CHECK(!PlayerCommandSurvives(kind, 0x80));
    }
    CHECK(PlayerCommandFlagsAllowed(PlayerCommandKind::DisableControls) == 0x7F);
    CHECK(PlayerCommandFlagsAllowed(PlayerCommandKind::EnableControls) == 0x7F);
    CHECK(PlayerCommandFlagsAllowed(PlayerCommandKind::AddItem) == 0);
    for (PlayerCommandKind k : {PlayerCommandKind::RemoveAllItems, PlayerCommandKind::RemoveAllTypedItems,
             PlayerCommandKind::GiveAllItems, PlayerCommandKind::GiveAllTypedItems})
    {
        CHECK(PlayerCommandFlagsAllowed(k) == 0x71);
        CHECK(PlayerCommandSurvives(k, static_cast<uint8_t>(5 << kCommandArgsShift | kCommandOnlyIfEmpty)));
        CHECK(!PlayerCommandSurvives(k, 0x02));
    }
}

TEST(truncated_messages_are_rejected)
{
    Bytes full = Encode(Hello{kProtocolVersion, "Courier"});
    for (size_t len = 1; len < full.size(); ++len)
    {
        Reader r(full.data(), len);
        MsgType t;
        Hello h;
        CHECK(r.Type(t) && !Decode(r, h));
    }
}

TEST(trailing_bytes_are_rejected)
{
    Bytes b = Encode(Welcome{1, "Host"});
    b.push_back(0);
    Reader r(b);
    MsgType t;
    Welcome w;
    CHECK(r.Type(t) && !Decode(r, w));
}

TEST(discord_overlay_is_recognised)
{
    auto blocked = [](const wchar_t* s) { return IsBlockedDll(s, wcslen(s)); };
    CHECK(blocked(L"C:\\Users\\Alex\\AppData\\Local\\Discord\\discord_hook\\DiscordHook.dll"));
    CHECK(blocked(L"discordhook.dll"));
    CHECK(blocked(L"D:/x/DISCORDHOOK.DLL"));
    CHECK(!blocked(L"NotDiscordHook.dll"));
    CHECK(!blocked(L"DiscordHook.dll.bak"));
    CHECK(!blocked(L"d3d9.dll"));
    CHECK(!blocked(L""));
    CHECK(!IsBlockedDll(nullptr, 15));
    const wchar_t padded[] = L"DiscordHook.dllXYZ";
    CHECK(IsBlockedDll(padded, 15));
}

TEST(timers_work_on_pcs_on_for_weeks)
{
    uint32_t now = 30u * 24 * 3600 * 1000;
    CHECK(coop::IsDue(now, 0));
    CHECK(coop::IsDue(now, now));
    CHECK(!coop::IsDue(now, now + 500));
    CHECK(coop::IsDue(now + 500, now + 500));
    CHECK(coop::IsDue(5, 0xFFFFFFF0u));
    CHECK(!coop::IsDue(0xFFFFFFF0u, 5));
    CHECK(!coop::IsDue(100, 200));
}

TEST(long_or_odd_names_are_rejected)
{
    Writer w(MsgType::Hello);
    w.U32(kProtocolVersion);
    w.U16(1000);
    Bytes b = w.Take();
    Reader r(b);
    MsgType t;
    Hello h;
    CHECK(r.Type(t) && !Decode(r, h));

    Bytes ctrl = Encode(Hello{kProtocolVersion, std::string("bad\nname")});
    Reader r2(ctrl);
    CHECK(r2.Type(t) && !Decode(r2, h));

    Bytes empty = Encode(Hello{kProtocolVersion, ""});
    Reader r3(empty);
    CHECK(r3.Type(t) && !Decode(r3, h));
}

TEST(sent_names_are_cut_to_the_limit)
{
    Bytes b = Encode(Hello{kProtocolVersion, std::string(100, 'a')});
    Reader r(b);
    MsgType t;
    Hello h;
    CHECK(r.Type(t) && Decode(r, h) && h.name.size() == kMaxNameLength);
}

TEST(friend_joins_host)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(buddy.MyPlayerId() == 1);
    CHECK(host.Players().size() == 1 && host.Players().begin()->second.name == "Buddy");

    buddy.Stop();
    CHECK(RunUntil({&host}, [&] { return host.Players().empty(); }));
}

TEST(second_host_on_same_port_fails)
{
    coop::Coop a, b;
    CHECK(a.Host(kTestPort, "A"));
    CHECK(!b.Host(kTestPort, "B"));
}

TEST(wrong_version_is_rejected)
{
    coop::Coop host;
    CHECK(host.Host(kTestPort, "Host"));
    Session raw;
    CHECK(raw.StartClient("127.0.0.1", kTestPort));

    bool rejected = false, disconnected = false;
    for (int i = 0; i < 300 && !disconnected; ++i)
    {
        host.Update();
        Event ev;
        while (raw.Poll(ev))
        {
            if (ev.kind == Event::Kind::Connected)
                raw.Send(ev.peer, Encode(Hello{kProtocolVersion + 1, "Old"}));
            else if (ev.kind == Event::Kind::Received)
            {
                Reader r(ev.data);
                MsgType t;
                rejected |= r.Type(t) && t == MsgType::Reject;
            }
            else
                disconnected = true;
        }
        Sleep(10);
    }
    CHECK(rejected && disconnected);
    CHECK(host.Players().empty());
}

TEST(garbage_gets_kicked)
{
    coop::Coop host;
    CHECK(host.Host(kTestPort, "Host"));
    Session raw;
    CHECK(raw.StartClient("127.0.0.1", kTestPort));

    bool disconnected = false;
    for (int i = 0; i < 300 && !disconnected; ++i)
    {
        host.Update();
        Event ev;
        while (raw.Poll(ev))
        {
            if (ev.kind == Event::Kind::Connected)
                raw.Send(ev.peer, Bytes{0xFF, 0x01, 0x02});
            disconnected |= ev.kind == Event::Kind::Disconnected;
        }
        Sleep(10);
    }
    CHECK(disconnected);
}

TEST(a_host_cant_announce_endless_players)
{
    Session raw;
    CHECK(raw.StartHost(kTestPort, 4));
    coop::Coop a;
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    bool welcomed = false;
    for (int i = 0; i < 300 && a.Remotes().size() < coop::kMaxFriends; ++i)
    {
        a.Update();
        Event ev;
        while (raw.Poll(ev))
            if (ev.kind == Event::Kind::Received && !welcomed)
            {
                welcomed = true;
                raw.Send(ev.peer, Encode(Welcome{1, "Evil"}));
                for (uint8_t id = 2; id < 22; ++id)
                    raw.Send(ev.peer, Encode(PlayerJoined{id, "P" + std::to_string(id)}));
            }
        Sleep(10);
    }
    for (int i = 0; i < 30; ++i)
    {
        a.Update();
        Sleep(10);
    }
    CHECK(welcomed && a.Remotes().size() == coop::kMaxFriends);
    a.Stop();
    raw.Stop();
}

TEST(player_state_round_trip)
{
    PlayerState in{3, 123456, 0xDA726, 1.5f, -20000.25f, 300.f, 3.1f, coop::Pose::kSneaking, 0x601, -0.7f};
    Bytes b = Encode(in);
    Reader r(b);
    MsgType type;
    PlayerState out;
    CHECK(r.Type(type) && type == MsgType::PlayerState && Decode(r, out));
    CHECK(out.playerId == 3 && out.timeMs == 123456 && out.space == 0xDA726);
    CHECK(out.x == 1.5f && out.y == -20000.25f && out.z == 300.f && out.heading == 3.1f);
    CHECK(out.flags == coop::Pose::kSneaking && out.moves == 0x601 && out.pitch == -0.7f);
}

TEST(looking_too_far_up_or_down_is_rejected)
{
    for (float pitch : {2.0f, -1.7f, std::nanf("")})
    {
        Bytes b = Encode(PlayerState{1, 0, 0, 0, 0, 0, 0, 0, 0, pitch});
        Reader r(b);
        MsgType type;
        PlayerState out;
        CHECK(r.Type(type) && !Decode(r, out));
    }
}

TEST(smoother_blends_where_they_look)
{
    coop::Smoother s;
    s.Add(0, coop::Pose{1, 0, 0, 0, 0, 0, 0, 0.2f}, 1000);
    s.Add(100, coop::Pose{1, 0, 0, 0, 0, 0, 0, 0.6f}, 1100);
    coop::Pose out;
    CHECK(s.Sample(1050 + coop::Smoother::kDelayMs, out) && out.pitch > 0.2f && out.pitch < 0.6f);
    CHECK(s.Sample(5000, out) && out.pitch == 0.6f);
}

TEST(movement_flags_keep_jumping)
{
    Bytes b = Encode(PlayerState{1, 0, 0, 0, 0, 0, 0, 0, 0xF201});
    Reader r(b);
    MsgType type;
    PlayerState out;
    CHECK(r.Type(type) && Decode(r, out) && out.moves == 0xF201);
}

TEST(unknown_player_flags_are_rejected)
{
    Bytes b = Encode(PlayerState{1, 0, 0, 0, 0, 0, 0, 0x80});
    Reader r(b);
    MsgType type;
    PlayerState out;
    CHECK(r.Type(type) && !Decode(r, out));
}

TEST(smoother_keeps_flags)
{
    coop::Smoother s;
    coop::Pose p;
    s.Add(0, {7, 0, 0, 0, 0, coop::Pose::kWeaponOut, 0x201}, 1000);
    s.Add(100, {7, 100, 0, 0, 0, 0}, 1100);
    CHECK(s.Sample(1050 + coop::Smoother::kDelayMs, p) && p.flags == coop::Pose::kWeaponOut && p.moves == 0x201);
    CHECK(s.Sample(5000, p) && p.flags == 0);
}

TEST(bad_numbers_are_rejected)
{
    for (float bad : {NAN, INFINITY, 1e9f})
    {
        Bytes b = Encode(PlayerState{1, 0, 0, bad, 0, 0, 0});
        Reader r(b);
        MsgType type;
        PlayerState out;
        CHECK(r.Type(type) && !Decode(r, out));
    }
}

TEST(smoother_blends_between_updates)
{
    coop::Smoother s;
    coop::Pose p;
    CHECK(!s.Sample(0, p));
    s.Add(0, {7, 0, 0, 0, 0}, 1000);
    s.Add(100, {7, 100, 0, 0, 0}, 1100);
    CHECK(s.Sample(1050 + coop::Smoother::kDelayMs, p) && p.x == 50 && p.space == 7);
    CHECK(s.Sample(5000, p) && p.x == 100);
    CHECK(s.Sample(0, p) && p.x == 0);
}

TEST(smoother_ignores_old_updates_and_jumps_between_places)
{
    coop::Smoother s;
    coop::Pose p;
    s.Add(100, {1, 0, 0, 0, 0}, 100);
    s.Add(50, {1, 999, 0, 0, 0}, 110);
    s.Add(200, {2, 100, 0, 0, 0}, 200);
    CHECK(s.Sample(150 + coop::Smoother::kDelayMs, p) && p.x == 0 && p.space == 1);
    CHECK(s.Sample(200 + coop::Smoother::kDelayMs, p) && p.x == 100 && p.space == 2);
}

TEST(smoother_turns_the_short_way)
{
    coop::Smoother s;
    coop::Pose p;
    s.Add(0, {0, 0, 0, 0, 6.2f}, 0);
    s.Add(100, {0, 0, 0, 0, 0.2f}, 100);
    CHECK(s.Sample(50 + coop::Smoother::kDelayMs, p) && (p.heading > 6.2f || p.heading < 0.2f));
}

TEST(gear_round_trip_and_limits)
{
    PlayerGear in{2, {0x1234, 0xABCDEF01}};
    Bytes b = Encode(in);
    Reader r(b);
    MsgType type;
    PlayerGear out;
    CHECK(r.Type(type) && type == MsgType::PlayerGear && Decode(r, out));
    CHECK(out.playerId == 2 && out.items == in.items);

    Bytes tooMany = {static_cast<uint8_t>(MsgType::PlayerGear), 1, static_cast<uint8_t>(kMaxGearItems + 1)};
    tooMany.resize(tooMany.size() + 4 * (kMaxGearItems + 1));
    Reader r2(tooMany);
    CHECK(r2.Type(type) && !Decode(r2, out));
}

TEST(players_see_each_other_gear)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyGear({30, 10, 10});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    a.SetMyGear({5});
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    auto gear = [](coop::Coop& c, uint8_t id) {
        auto it = c.Remotes().find(id);
        return it == c.Remotes().end() ? std::vector<uint32_t>{} : it->second.gear;
    };
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return gear(b, 0) == std::vector<uint32_t>{10, 30} && gear(b, a.MyPlayerId()) == std::vector<uint32_t>{5};
    }));
    host.SetMyGear({});
    CHECK(RunUntil({&host, &a, &b}, [&] { return gear(a, 0).empty() && gear(b, 0).empty(); }));
    b.Stop();
    a.Stop();
    host.Stop();
}

TEST(friends_hits_reach_the_host_checked)
{
    Hit in{3, 0x1234, 25.5f};
    Bytes b = Encode(in);
    Reader r(b);
    MsgType type;
    Hit out;
    CHECK(r.Type(type) && type == MsgType::Hit && Decode(r, out));
    CHECK(out.playerId == 3 && out.targetRef == 0x1234 && out.damage == 25.5f && !out.killed);
    Bytes killing = Encode(Hit{3, 0x1234, 40, true});
    Reader rk(killing);
    CHECK(rk.Type(type) && Decode(rk, out) && out.killed);
    killing.back() = 2;
    Reader rb(killing);
    CHECK(rb.Type(type) && !Decode(rb, out));

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    a.ReportHit(0, 10);
    a.ReportHit(0x55, -5);
    a.ReportHit(0x55, 1e6f);
    a.ReportHit(0x77, 12.5f, true);
    std::vector<coop::HitReport> hits;
    CHECK(RunUntil({&host, &a}, [&] {
        for (auto& h : host.TakeHits())
            hits.push_back(h);
        return !hits.empty();
    }));
    CHECK(hits.size() == 1 && hits[0].playerId == a.MyPlayerId() && hits[0].targetRef == 0x77 && hits[0].damage == 12.5f &&
        hits[0].killed);
    host.ReportHit(0x77, 5);
    a.Stop();
    host.Stop();
}

TEST(health_limits_and_damage_reach_only_that_friend)
{
    PlayerHealth h{1, 50, 100};
    Bytes b = Encode(h);
    Reader r(b);
    MsgType type;
    PlayerHealth out;
    CHECK(r.Type(type) && type == MsgType::PlayerHealth && Decode(r, out) && out.health == 50 && out.maxHealth == 100);
    Bytes noMax = Encode(PlayerHealth{1, 50, 0});
    Reader r2(noMax);
    CHECK(r2.Type(type) && !Decode(r2, out));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyHealth(80, 100);
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(b2.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b2}, [&] { return b2.GetFriendState() == coop::FriendState::Joined; }));
    a.SetMyHealth(40, 120);
    auto healthOf = [](coop::Coop& c, uint8_t id) {
        auto it = c.Remotes().find(id);
        return it == c.Remotes().end() ? -1.f : it->second.health;
    };
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return healthOf(a, 0) == 80 && healthOf(b2, 0) == 80 && healthOf(b2, a.MyPlayerId()) == 40 &&
            healthOf(host, a.MyPlayerId()) == 40;
    }));

    host.DamagePlayer(a.MyPlayerId(), 15);
    float taken = 0;
    CHECK(RunUntil({&host, &a, &b2}, [&] { taken += a.TakeDamage(); return taken > 0; }));
    CHECK(taken == 15 && b2.TakeDamage() == 0);
    b2.Stop();
    a.Stop();
    host.Stop();
}

TEST(downed_players_are_revived_only_up_close)
{
    Bytes bad = Encode(GameOver{static_cast<GameOverReason>(7), 0});
    Reader r(bad);
    MsgType type;
    GameOver over;
    CHECK(r.Type(type) && type == MsgType::GameOver && !Decode(r, over));

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    uint8_t id = a.MyPlayerId();
    host.SetMyHealth(80, 100);
    host.SetMyPose({5, 1000, 0, 0, 0});
    a.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyHealth(0, 100);
    coop::Pose p;
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = host.Remotes().find(id);
        return it != host.Remotes().end() && it->second.Downed() && it->second.motion.Sample(GetTickCount(), p) &&
            a.Remotes().count(0) && !a.Remotes().at(0).Downed();
    }));

    host.Revive(id);
    a.Revive(0);
    RunUntil({&host, &a}, [&] { return false; }, 200);
    CHECK(!a.TakeRevived() && !host.TakeRevived());

    host.SetMyPose({5, 100, 0, 0, 0});
    host.Revive(id);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeRevived(); }));
    a.SetMyHealth(30, 100);
    net::GameOver out;
    CHECK(!host.TakeGameOver(out) && !a.TakeGameOver(out));
    a.Stop();
    host.Stop();
}

TEST(a_mode_change_message_carries_only_the_two_switches)
{
    MsgType type;
    net::ModeChange m;
    Bytes ok = Encode(net::ModeChange{coop::SaveMode{coop::GameMode::Balanced, false}});
    Reader r1(ok);
    CHECK(r1.Type(type) && type == MsgType::Mode && Decode(r1, m) && m.mode.mode == coop::GameMode::Balanced &&
        !m.mode.friendlyFire);
    auto bad = [&](uint8_t mode, uint8_t ff, bool extra) {
        net::Writer w(MsgType::Mode);
        w.U8(mode);
        w.U8(ff);
        if (extra)
            w.U8(0);
        Bytes b = w.Take();
        Reader r(b);
        net::ModeChange out;
        return r.Type(type) && !Decode(r, out);
    };
    CHECK(bad(0, 0, false));
    CHECK(bad(3, 0, false));
    CHECK(bad(1, 2, false));
    CHECK(bad(1, 0, true));
}

TEST(downed_players_are_dragged_up_close_and_dont_bleed_out_meanwhile)
{
    MsgType type;
    net::Drag m;
    Bytes self = Encode(net::Drag{1, 1, true});
    Reader r1(self);
    CHECK(r1.Type(type) && type == MsgType::Drag && !Decode(r1, m));
    Bytes ok = Encode(net::Drag{2, 3, true});
    Reader r2(ok);
    CHECK(r2.Type(type) && Decode(r2, m) && m.dragger == 2 && m.target == 3 && m.on);

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    uint8_t id = a.MyPlayerId();
    host.SetMyHealth(80, 100);
    host.SetMyPose({5, 1000, 0, 0, 0});
    a.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyHealth(0, 100);
    coop::Pose p;
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = host.Remotes().find(id);
        return it != host.Remotes().end() && it->second.Downed() && it->second.motion.Sample(GetTickCount(), p) &&
            a.Remotes().count(0) && !a.Remotes().at(0).Downed();
    }));

    host.Drag(id, true);
    RunUntil({&host, &a}, [&] { return false; }, 200);
    CHECK(host.DraggedBy(id) == -1 && a.DraggedBy(id) == -1);

    host.SetBleedOutMs(300);
    host.SetMyPose({5, 100, 0, 0, 0});
    host.Drag(id, true);
    CHECK(host.DraggedBy(id) == 0 && host.Dragging(0) == id);
    CHECK(RunUntil({&host, &a}, [&] { return a.DraggedBy(id) == 0; }));
    a.Drag(0, true);
    RunUntil({&host, &a}, [&] { return false; }, 600);
    net::GameOver out;
    CHECK(!host.TakeGameOver(out) && !a.TakeGameOver(out) && host.DraggedBy(0) == -1);

    host.Drag(id, false);
    CHECK(RunUntil({&host, &a}, [&] { return a.DraggedBy(id) == -1; }));
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeGameOver(out); }));
    CHECK(out.reason == GameOverReason::BledOut && out.playerId == id);
    a.Stop();
    host.Stop();
}

TEST(a_heal_message_has_two_players_a_skill_and_a_number)
{
    MsgType type;
    net::HealAlly m;
    Bytes ok = Encode(net::HealAlly{2, 0, coop::kStimpak, 65, true, 7});
    Reader r1(ok);
    CHECK(r1.Type(type) && type == MsgType::HealAlly && Decode(r1, m) && m.giver == 2 && m.target == 0 &&
        m.item == coop::kStimpak && m.medicine == 65 && m.fastMetabolism && m.seq == 7);
    auto bad = [&](net::HealAlly h) { Bytes b = Encode(h); Reader r(b); return r.Type(type) && !Decode(r, m); };
    CHECK(bad(net::HealAlly{1, 1, coop::kStimpak, 10, false, 1}));
    CHECK(bad(net::HealAlly{1, 2, coop::kStimpak, 101, false, 1}));
    Bytes longer = Encode(net::HealAlly{1, 2, coop::kStimpak, 10, false, 1});
    longer.push_back(0);
    Reader r2(longer);
    CHECK(r2.Type(type) && !Decode(r2, m));
    net::HealRefused f;
    Bytes refused = Encode(net::HealRefused{9, coop::kSuperStimpak});
    Reader r3(refused);
    CHECK(r3.Type(type) && type == MsgType::HealRefused && Decode(r3, f) && f.seq == 9 && f.item == coop::kSuperStimpak);
}

TEST(a_heal_counts_the_givers_medicine_and_fast_metabolism)
{
    auto about = [](float a, float b) { return a > b - 0.1f && a < b + 0.1f; };
    CHECK(about(coop::HealAmount(coop::kStimpak, 15, false), 39));
    CHECK(about(coop::HealAmount(coop::kStimpak, 65, false), 69));
    CHECK(about(coop::HealAmount(coop::kStimpak, 65, true), 82.8f));
    CHECK(about(coop::HealAmount(coop::kSuperStimpak, 0, false), 60) && about(coop::HealAmount(coop::kStimpak, 250, false), 90));
    CHECK(about(coop::HealCorrection(coop::kStimpak, 65, false, 15, false), 30));
    CHECK(about(coop::HealCorrection(coop::kStimpak, 15, false, 65, true), 39 - 82.8f));
    CHECK(about(coop::HealCorrection(coop::kStimpak, 40, true, 40, true), 0));
    CHECK(about(coop::HealAmount(coop::kStimpak, 15, false, true), 26));
    CHECK(about(coop::HealAmount(coop::kSuperStimpak, 100, true, true), 144));
    CHECK(about(coop::HealCorrection(coop::kStimpak, 65, false, 15, false, true), 20));
    CHECK(coop::HealAmount(0x0001519E, 50, false) == 0 && !coop::IsHealItem(0x0001519E));
}

TEST(heals_reach_the_target_once_and_refused_ones_come_back)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    uint8_t id = a.MyPlayerId();
    host.SetMyHealth(50, 100);
    host.SetMyPose({5, 1000, 0, 0, 0});
    a.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyHealth(40, 100);
    coop::Pose p;
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = host.Remotes().find(id);
        return it != host.Remotes().end() && it->second.health == 40 && it->second.motion.Sample(GetTickCount(), p) &&
            a.Remotes().count(0) && a.Remotes().at(0).health == 50;
    }));
    net::HealAlly got;
    uint32_t back = 0;

    a.GiveHeal(0, coop::kStimpak, 50, false);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeHealRefund(back); }) && back == coop::kStimpak);
    CHECK(!host.TakeHeal(got));

    host.SetMyPose({5, 100, 0, 0, 0});
    RunUntil({&host, &a}, [&] { return false; }, 1100);
    a.GiveHeal(0, coop::kSuperStimpak, 50, true);
    CHECK(RunUntil({&host, &a}, [&] { return host.TakeHeal(got); }));
    CHECK(got.giver == id && got.target == 0 && got.item == coop::kSuperStimpak && got.medicine == 50 &&
        got.fastMetabolism && got.seq == 2);

    a.GetSession().Send(1, Encode(got), true);
    a.GiveHeal(0, coop::kStimpak, 50, false);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeHealRefund(back); }) && back == coop::kStimpak);
    RunUntil({&host, &a}, [&] { return false; }, 200);
    CHECK(!host.TakeHeal(got) && !a.TakeHealRefund(back));

    RunUntil({&host, &a}, [&] { return false; }, 1100);
    a.GetSession().Send(1, Encode(net::HealAlly{id, 0, 0x0001519E, 50, false, 10}), true);
    a.GetSession().Send(1, Encode(net::HealAlly{static_cast<uint8_t>(id + 1), 0, coop::kStimpak, 50, false, 11}), true);
    RunUntil({&host, &a}, [&] { return false; }, 300);
    CHECK(!host.TakeHeal(got) && !a.TakeHealRefund(back));

    host.GiveHeal(id, coop::kStimpak, 100, false);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeHeal(got); }));
    CHECK(got.giver == 0 && got.target == id && got.medicine == 100);
    a.SetMyHealth(100, 100);
    CHECK(RunUntil({&host, &a}, [&] { return host.Remotes().at(id).health == 100; }));
    RunUntil({&host, &a}, [&] { return false; }, 1100);
    host.GiveHeal(id, coop::kStimpak, 100, false);
    CHECK(host.TakeHealRefund(back) && back == coop::kStimpak);

    a.SetMyHealth(0, 100);
    CHECK(RunUntil({&host, &a}, [&] { return host.Remotes().at(id).Downed(); }));
    RunUntil({&host, &a}, [&] { return false; }, 1100);
    host.GiveHeal(id, coop::kStimpak, 100, false);
    CHECK(host.TakeHealRefund(back));
    a.Stop();
    CHECK(RunUntil({&host}, [&] { return host.Remotes().empty(); }));
    host.GiveHeal(id, coop::kStimpak, 100, false);
    CHECK(host.TakeHealRefund(back));
    CHECK(!a.TakeHeal(got));
    host.Stop();
}

TEST(heals_arrive_once_under_lag_and_loss)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    uint8_t id = a.MyPlayerId();
    a.GetSession().SetFakeLag({200, 0, 5});
    host.GetSession().SetFakeLag({200, 0, 5});
    host.SetMyHealth(10, 1000);
    host.SetMyPose({5, 100, 0, 0, 0});
    a.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyHealth(40, 100);
    coop::Pose p;
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = host.Remotes().find(id);
        return it != host.Remotes().end() && it->second.motion.Sample(GetTickCount(), p) && a.Remotes().count(0);
    }, 5000));
    int heals = 0, refunds = 0;
    net::HealAlly got;
    uint32_t back = 0;
    auto count = [&] {
        while (host.TakeHeal(got))
            ++heals;
        while (a.TakeHealRefund(back))
            ++refunds;
        return false;
    };
    for (int i = 0; i < 5; ++i)
    {
        a.GiveHeal(0, coop::kStimpak, 30, false);
        RunUntil({&host, &a}, count, 1300);
    }
    RunUntil({&host, &a}, count, 2000);
    CHECK(heals + refunds == 5 && heals >= 3);
    a.Stop();
    host.Stop();
}

TEST(a_drag_ends_when_they_are_revived)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    uint8_t id = a.MyPlayerId();
    a.SetMyHealth(90, 100);
    a.SetMyPose({5, 50, 0, 0, 0});
    host.SetMyPose({5, 0, 0, 0, 0});
    host.SetMyHealth(0, 100);
    coop::Pose p;
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = host.Remotes().find(id);
        return it != host.Remotes().end() && it->second.motion.Sample(GetTickCount(), p) && it->second.maxHealth > 0 &&
            a.Remotes().count(0) && a.Remotes().at(0).Downed();
    }));
    a.Drag(0, true);
    CHECK(RunUntil({&host, &a}, [&] { return host.DraggedBy(0) == id && a.Dragging(id) == 0; }));
    a.Revive(0);
    CHECK(RunUntil({&host, &a}, [&] { return host.TakeRevived(); }));
    CHECK(RunUntil({&host, &a}, [&] { return host.DraggedBy(0) == -1 && a.DraggedBy(0) == -1; }));
    a.Stop();
    host.Stop();
}

TEST(a_revived_host_is_up_straight_away)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    host.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyPose({5, 100, 0, 0, 0});
    a.SetMyHealth(50, 100);
    CHECK(RunUntil({&host, &a}, [&] {
        return host.Remotes().count(a.MyPlayerId()) && host.Remotes().at(a.MyPlayerId()).maxHealth > 0;
    }));
    host.SetMyHealth(0, 100);
    CHECK(RunUntil({&host, &a}, [&] { return a.Remotes().count(0) && a.Remotes().at(0).Downed(); }));
    a.Revive(0);
    CHECK(RunUntil({&host, &a}, [&] { return host.TakeRevived(); }));
    host.SetBleedOutMs(300);
    RunUntil({&host, &a}, [&] { return false; }, 500);
    net::GameOver out;
    CHECK(!host.TakeGameOver(out) && !a.TakeGameOver(out));
    CHECK(!a.Remotes().at(0).Downed());
    a.Stop();
    host.Stop();
}

TEST(game_over_when_everyone_is_down_or_someone_bleeds_out)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    a.SetMyHealth(50, 100);
    CHECK(RunUntil({&host, &a}, [&] { return host.Remotes().count(a.MyPlayerId()) && host.Remotes().at(a.MyPlayerId()).maxHealth > 0; }));
    host.SetMyHealth(0, 100);
    RunUntil({&host, &a}, [&] { return false; }, 300);
    net::GameOver out;
    CHECK(!host.TakeGameOver(out));

    a.SetMyHealth(-5, 100);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeGameOver(out); }));
    CHECK(out.reason == GameOverReason::AllDown && host.TakeGameOver(out));

    host.SetMyHealth(100, 100);
    a.SetMyHealth(100, 100);
    RunUntil({&host, &a}, [&] { return false; }, 300);
    host.SetBleedOutMs(300);
    a.SetMyHealth(0, 100);
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeGameOver(out); }));
    CHECK(out.reason == GameOverReason::BledOut && out.playerId == a.MyPlayerId());
    a.Stop();
    host.Stop();
}

TEST(a_scripted_death_ends_the_game_for_everyone)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    net::GameOver out;
    a.KilledByScript();
    CHECK(RunUntil({&host, &a}, [&] { return a.TakeGameOver(out); }));
    CHECK(out.reason == GameOverReason::Killed && out.playerId == a.MyPlayerId());
    CHECK(host.TakeGameOver(out) && out.reason == GameOverReason::Killed && out.playerId == a.MyPlayerId());
    a.Stop();
    host.Stop();

    coop::Coop host2, b;
    CHECK(host2.Host(kTestPort, "Host"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host2, &b}, [&] { return b.GetFriendState() == coop::FriendState::Joined; }));
    host2.KilledByScript();
    CHECK(RunUntil({&host2, &b}, [&] { return b.TakeGameOver(out); }));
    CHECK(out.reason == GameOverReason::Killed && out.playerId == 0);
    b.Stop();
    host2.Stop();
}

TEST(attacks_reach_everyone_else)
{
    MsgType t;
    net::Attack m;
    Bytes none = Encode(net::Attack{1, 0});
    Reader r1(none);
    CHECK(r1.Type(t) && t == MsgType::Attack && !Decode(r1, m));
    Bytes many = Encode(net::Attack{1, static_cast<uint8_t>(kMaxShots + 1)});
    Reader r2(many);
    CHECK(r2.Type(t) && !Decode(r2, m));
    Bytes ok = Encode(net::Attack{2, 3});
    Reader r3(ok);
    CHECK(r3.Type(t) && Decode(r3, m) && m.playerId == 2 && m.shots == 3);

    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] { return a.Remotes().size() == 2 && b.Remotes().size() == 2; }));
    a.Attack(0);
    a.Attack(200);
    host.Attack(1);
    std::vector<coop::AttackReport> atHost, atA, atB;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& x : host.TakeAttacks()) atHost.push_back(x);
        for (auto& x : a.TakeAttacks()) atA.push_back(x);
        for (auto& x : b.TakeAttacks()) atB.push_back(x);
        return atHost.size() >= 1 && atA.size() >= 1 && atB.size() >= 2;
    }));
    CHECK(atHost.size() == 1 && atHost[0].playerId == a.MyPlayerId() && atHost[0].shots == kMaxShots);
    CHECK(atA.size() == 1 && atA[0].playerId == coop::kHostPlayerId && atA[0].shots == 1);
    bool fromA = false, fromHost = false;
    for (auto& x : atB)
    {
        fromA = fromA || (x.playerId == a.MyPlayerId() && x.shots == kMaxShots);
        fromHost = fromHost || (x.playerId == coop::kHostPlayerId && x.shots == 1);
    }
    CHECK(atB.size() == 2 && fromA && fromHost);
    b.Stop();
    a.Stop();
    host.Stop();
}

TEST(explosions_are_shown_where_they_went_off)
{
    MsgType t;
    net::ExplosionAt e;
    Bytes ok = Encode(net::ExplosionAt{0x179DA, 0xDA726, -70868.f, 2014.f, 8366.f});
    Reader r1(ok);
    CHECK(r1.Type(t) && t == MsgType::ExplosionAt && Decode(r1, e) && e.form == 0x179DA && e.space == 0xDA726 &&
        e.x == -70868.f && e.y == 2014.f && e.z == 8366.f);
    for (net::ExplosionAt bad : {net::ExplosionAt{0, 0xDA726}, net::ExplosionAt{0xFF001343, 0xDA726},
             net::ExplosionAt{0x179DA, 0}, net::ExplosionAt{0x179DA, 0xDA726, 1e9f}})
    {
        Bytes b = Encode(bad);
        Reader r(b);
        CHECK(r.Type(t) && !Decode(r, e));
    }
    Bytes longer = Encode(net::ExplosionAt{0x179DA, 0xDA726});
    longer.push_back(0);
    Reader r2(longer);
    CHECK(r2.Type(t) && !Decode(r2, e));

    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    std::vector<coop::Coop*> all{&host, &a, &b};
    CHECK(RunUntil(all, [&] { return a.Remotes().size() == 2 && b.Remotes().size() == 2; }));
    a.ShareExplosion({0x179DA, 0xDA726, 1, 2, 3});
    host.ShareExplosion({0x5F9CD, 0xDA726, 4, 5, 6});
    std::vector<net::ExplosionAt> atHost, atA, atB;
    auto take = [&] {
        for (auto& x : host.TakeExplosions()) atHost.push_back(x);
        for (auto& x : a.TakeExplosions()) atA.push_back(x);
        for (auto& x : b.TakeExplosions()) atB.push_back(x);
    };
    CHECK(RunUntil(all, [&] { take(); return atHost.size() >= 1 && atA.size() >= 1 && atB.size() >= 2; }));
    RunUntil(all, [&] { take(); return false; }, 100);
    CHECK(atHost.size() == 1 && atHost[0].form == 0x179DA && atHost[0].x == 1);
    CHECK(atA.size() == 1 && atA[0].form == 0x5F9CD && atA[0].z == 6);
    CHECK(atB.size() == 2);

    atHost.clear();
    atB.clear();
    for (int i = 0; i < 40; ++i)
        a.ShareExplosion({0x179DA, 0xDA726, float(i), 0, 0});
    RunUntil(all, [&] { take(); return false; }, 300);
    CHECK(atHost.size() >= coop::kMaxExplosionsPerSecond - 1 && atHost.size() <= 2 * coop::kMaxExplosionsPerSecond);
    CHECK(atB.size() == atHost.size());
    b.Stop();
    a.Stop();
    host.Stop();
}

TEST(npc_states_round_trip_and_checks)
{
    auto decodes = [](const NpcStates& in, NpcStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::NpcStates && Decode(r, out);
    };
    NpcStates in{1234, 0xDA726, {{0x104C79, 1, 2, 3, 0.5f, coop::Pose::kWeaponOut, 0x0201, 80, 100, 0x12345, 0x8F216},
        {0x1234, 4, 5, 6, 0, kNpcDead, 0, 0, 50, 0, 0}}};
    NpcStates out;
    CHECK(decodes(in, out) && out.timeMs == 1234 && out.space == 0xDA726 && out.npcs.size() == 2);
    NpcStates gore{1, 0xDA726, {{0x104C79, 1, 2, 3, 0, 0, 0, 80, 100}, {0x1234, 4, 5, 6, 0, kNpcDead, 0, 0, 50}}};
    gore.npcs[0].limbs = 0x0002;
    gore.npcs[1].limbs = 0x0402;
    NpcStates goreOut;
    CHECK(decodes(gore, goreOut) && goreOut.npcs[0].limbs == 0 && goreOut.npcs[1].limbs == 0x0402);
    gore.npcs[1].limbs = 0x8000;
    CHECK(!decodes(gore, goreOut));
    CHECK(out.npcs[0].ref == 0x104C79 && out.npcs[0].z == 3 && out.npcs[0].flags == coop::Pose::kWeaponOut &&
        out.npcs[0].moves == 0x0201 && out.npcs[0].health == 80 && out.npcs[0].maxHealth == 100 &&
        out.npcs[0].idle == 0x12345 && out.npcs[0].weapon == 0x8F216 && out.npcs[1].flags == kNpcDead && out.npcs[1].maxHealth == 50);

    for (uint32_t bad : {0u, 0x14u, 0xFF000801u})
    {
        NpcStates m = in;
        m.npcs[1].ref = bad;
        CHECK(!decodes(m, out));
    }
    NpcStates twice = in;
    twice.npcs[1].ref = twice.npcs[0].ref;
    CHECK(!decodes(twice, out));
    NpcStates odd = in;
    odd.npcs[0].flags = 0x10;
    CHECK(!decodes(odd, out));
    for (int i = 0; i < 5; ++i)
    {
        NpcStates m = in;
        if (i == 4) m.npcs[0].weapon = 0xFF000124;
        if (i == 0) m.npcs[0].maxHealth = 0;
        if (i == 1) m.npcs[0].maxHealth = kMaxHealth * 2;
        if (i == 2) m.npcs[0].health = -kMaxHealth * 2;
        if (i == 3) m.npcs[0].idle = 0xFF000123;
        CHECK(!decodes(m, out));
    }
    NpcStates nowhere = in;
    nowhere.space = 0;
    CHECK(!decodes(nowhere, out));

    NpcStates many{1, 2, {}};
    for (uint32_t i = 0; i < kMaxNpcsPerMessage + 5; ++i)
        many.npcs.push_back({0x1000 + i, 0, 0, 0, 0, 0, 0, 10, 10, 0});
    CHECK(decodes(many, out) && out.npcs.size() == kMaxNpcsPerMessage);
    Bytes b = Encode(many);
    b[9] = static_cast<uint8_t>(kMaxNpcsPerMessage + 1);
    b.insert(b.end(), 39, 0);
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
}

TEST(levelled_npcs_carry_the_hosts_roll)
{
    auto decodes = [](const NpcStates& in, NpcStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::NpcStates && Decode(r, out);
    };
    NpcStates in{1, 0xDA726, {{0x159615, 1, 2, 3, 0, coop::Pose::kWeaponOut, 0, 65, 65}}};
    in.npcs[0].rolled = 0x14F3FD;
    NpcStates out;
    CHECK(decodes(in, out) && out.npcs[0].rolled == 0x14F3FD);
    in.npcs[0].rolled = 0xFF000900;
    CHECK(!decodes(in, out));

    using coop::RollMatch;
    CHECK(coop::CompareRolls(0x14F3FD, 0x157B25) == RollMatch::Different);
    CHECK(coop::CompareRolls(0x14F3FD, 0x14F3FD) == RollMatch::Same);
    CHECK(coop::CompareRolls(0, 0x157B25) == RollMatch::Unknown);
    CHECK(coop::CompareRolls(0x14F3FD, 0) == RollMatch::Unknown);
    auto recipe = coop::MakeCopyFrom(0x0D7F3C, 0x08D381, true);
    CHECK(recipe.from == 0x0D7F3C && recipe.withRoll == 0x08D381);
    recipe = coop::MakeCopyFrom(0x159608, 0x14F3FD, true);
    CHECK(recipe.from == 0x159608 && recipe.withRoll == 0x14F3FD);
    recipe = coop::MakeCopyFrom(0x159608, 0x14F3FD, false);
    CHECK(recipe.from == 0x14F3FD && recipe.withRoll == 0);
    recipe = coop::MakeCopyFrom(0, 0x14F3FD, true);
    CHECK(recipe.from == 0x14F3FD && recipe.withRoll == 0);
    recipe = coop::MakeCopyFrom(0x159608, 0, true);
    CHECK(recipe.from == 0x159608 && recipe.withRoll == 0);

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    std::vector<NpcState> npcs{{0x159615, 1, 2, 3, 0, 0, 0, 65, 65}};
    npcs[0].rolled = 0x14F3FD;
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return a.Npcs().count(0x159615) && a.Npcs().at(0x159615).rolled == 0x14F3FD; }));
    npcs[0].rolled = 0x157B25;
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return a.Npcs().at(0x159615).rolled == 0x157B25; }, 500));
    a.Stop();
    host.Stop();
}

TEST(friends_see_the_hosts_npcs_and_forget_the_ones_it_stops_sharing)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    std::vector<NpcState> npcs;
    for (uint32_t i = 0; i < coop::kMaxNpcs + 3; ++i)
        npcs.push_back({0x5000 + i, static_cast<float>(i), 0, 0, 0, 0, 0, 10, 10, 0});
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return a.Npcs().size() == coop::kMaxNpcs; }));
    CHECK(a.Npcs().count(0x5000) && !a.Npcs().count(0x5000 + coop::kMaxNpcs));
    coop::Pose p;
    CHECK(a.Npcs().at(0x5001).motion.Sample(GetTickCount() + 1000, p) && p.space == 0x777 && p.x == 1);

    npcs.resize(1);
    npcs[0].x = 500;
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] {
        coop::Pose q;
        return a.Npcs().size() == 1 && a.Npcs().at(0x5000).motion.Sample(GetTickCount() + 1000, q) && q.x == 500;
    }, coop::kNpcTimeoutMs + 2000));
    a.Stop();
    host.Stop();
}

TEST(npcs_made_while_playing_need_a_base_and_all_npcs_carry_gear)
{
    auto decodes = [](const NpcStates& in, NpcStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::NpcStates && Decode(r, out);
    };
    NpcStates in{1, 0xDA726, {{0xFF000801, 1, 2, 3, 0, 0, 0, 50, 50, 0, 0, 0x101440}}};
    NpcStates out;
    CHECK(decodes(in, out) && out.npcs[0].ref == 0xFF000801 && out.npcs[0].base == 0x101440);
    for (uint32_t base : {0u, 0xFF000900u})
    {
        NpcStates m = in;
        m.npcs[0].base = base;
        CHECK(!decodes(m, out));
    }

    auto gearDecodes = [](const NpcGear& in, NpcGear& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::NpcGear && Decode(r, out);
    };
    NpcGear gear{0xFF000801, {{0x1234, 35}, {0x5678, kNoCondition}}};
    NpcGear got;
    CHECK(gearDecodes(gear, got) && got.ref == 0xFF000801 && got.items == gear.items);
    gear.ref = 0x104C80;
    CHECK(gearDecodes(gear, got) && got.ref == 0x104C80 && got.items == gear.items);
    for (int i = 0; i < 5; ++i)
    {
        NpcGear m = gear;
        if (i == 0) m.ref = 0;
        if (i == 1) m.ref = 0x14;
        if (i == 2) m.items[1].item = 0;
        if (i == 3) m.items[1].item = 0xFF000123;
        if (i == 4) m.items[0].health = 101;
        CHECK(!gearDecodes(m, got));
    }
    NpcGear lots{0xFF000801, {}};
    for (uint32_t i = 0; i < kMaxGearItems + 5; ++i)
        lots.items.push_back({0x1000 + i, 100});
    CHECK(gearDecodes(lots, got) && got.items.size() == kMaxGearItems);

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    host.SetNpcGear(0xFF000801, {{0x5678, 50}, {0x1234, 35}, {0x1234, 35}, {0xFF000002, 100}, {0x9999, 200}});
    std::vector<NpcState> both = in.npcs;
    both.push_back({0x104C80, 4, 5, 6, 0, 0, 0, 65, 65, 0, 0, 0});
    both.push_back({0x104C81, 7, 8, 9, 0, 0, 0, 45, 45, 0, 0, 0});
    host.SetNpcGear(0x104C80, {{0x153A0E, 100}, {0x33598, 40}});
    host.SetNpcGear(0x104C81, {});
    host.SetNpcs(0xDA726, both);
    CHECK(RunUntil({&host, &a}, [&] {
        auto it = a.Npcs().find(0xFF000801), placed = a.Npcs().find(0x104C80), bare = a.Npcs().find(0x104C81);
        return it != a.Npcs().end() && it->second.gearChanges > 0 && placed != a.Npcs().end() &&
            placed->second.gearChanges > 0 && bare != a.Npcs().end() && bare->second.gearChanges > 0;
    }, coop::kNpcGearResendMs + 2000));
    const coop::RemoteNpc& npc = a.Npcs().at(0xFF000801);
    CHECK(npc.base == 0x101440 && npc.gear == std::vector<WornItem>({{0x1234, 35}, {0x5678, 50}}));
    CHECK(a.Npcs().at(0x104C80).gear == std::vector<WornItem>({{0x33598, 40}, {0x153A0E, 100}}));
    CHECK(a.Npcs().at(0x104C81).gear.empty());
    a.SetNpcGear(0xFF000801, {{1, 100}});
    a.Stop();
    host.Stop();
}

TEST(npc_gun_shots_are_counted_once_each)
{
    coop::ShotCounter single;
    uint32_t shots = single.Look(true, true, 0, false);
    shots += single.Look(false, false, 0, true);
    shots += single.Look(true, true, 0, false);
    CHECK(shots == 2);

    coop::ShotCounter semi;
    shots = semi.Look(true, true, 1, false);
    shots += semi.Look(false, true, 0, false);
    shots += semi.Look(true, true, 0, false);
    shots += semi.Look(false, true, 1, false);
    shots += semi.Look(false, false, 0, false);
    CHECK(shots == 2);

    coop::ShotCounter automatic;
    shots = automatic.Look(true, true, 1, false);
    shots += automatic.Look(false, true, 3, false);
    shots += automatic.Look(false, true, 2, false);
    shots += automatic.Look(false, false, 0, false);
    CHECK(shots == 6);

    coop::ShotCounter stale;
    shots = stale.Look(true, true, 0, false);
    shots += stale.Look(false, false, 0, false);
    shots += stale.Look(false, true, 3, false);
    CHECK(shots == 4);
}

TEST(attack_up_and_down_versions_only_with_the_weapon_layer_playing)
{
    struct Actor
    {
        bool levelFills = true;
        bool upEmpties = false;
        bool layer = false;
        std::vector<int> played;
        int Attack()
        {
            return coop::PlayAttackVersions(
                [this](int version) {
                    played.push_back(version);
                    if (version == 0 && levelFills)
                        layer = true;
                    if (version == 1 && upEmpties)
                        layer = false;
                },
                [this] { return layer; });
        }
    };
    Actor normal;
    CHECK(normal.Attack() == 0 && normal.played == std::vector<int>({0, 1, 2}));

    Actor revived;
    revived.levelFills = false;
    CHECK(revived.Attack() == 2 && revived.played == std::vector<int>({0}));

    Actor emptied;
    emptied.upEmpties = true;
    CHECK(emptied.Attack() == 1 && emptied.played == std::vector<int>({0, 1}));

    Actor already;
    already.levelFills = false;
    already.layer = true;
    CHECK(already.Attack() == 0 && already.played == std::vector<int>({0, 1, 2}));
}

TEST(npc_attacks_round_trip_and_checks)
{
    auto decodes = [](const NpcAttacks& in, NpcAttacks& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::NpcAttacks && Decode(r, out);
    };
    NpcAttacks in{{{0x104C79, 3, false}, {0x1234, 0, true}}};
    NpcAttacks out;
    CHECK(decodes(in, out) && out.attacks.size() == 2 && out.attacks[0].ref == 0x104C79 && out.attacks[0].shots == 3 &&
        !out.attacks[0].reload && out.attacks[1].shots == 0 && out.attacks[1].reload);

    CHECK(!decodes(NpcAttacks{}, out));
    for (int i = 0; i < 5; ++i)
    {
        NpcAttacks m = in;
        if (i == 0) m.attacks[1].reload = false;
        if (i == 1) m.attacks[1].shots = kMaxShots + 1;
        if (i == 2) m.attacks[1].ref = m.attacks[0].ref;
        if (i == 3) m.attacks[1].ref = 0x14;
        if (i == 4) m.attacks[1].ref = 0;
        CHECK(!decodes(m, out));
    }
    NpcAttacks made{{{0xFF000801, 1, false}}};
    CHECK(decodes(made, out) && out.attacks[0].ref == 0xFF000801);
    NpcAttacks many;
    for (uint32_t i = 0; i < kMaxNpcsPerMessage + 5; ++i)
        many.attacks.push_back({0x1000 + i, 1, false});
    CHECK(decodes(many, out) && out.attacks.size() == kMaxNpcsPerMessage);
    CHECK(decodes(NpcAttacks{{{0x1234, 0, false, true}}}, out) && out.attacks[0].release && !out.attacks[0].reload &&
        out.attacks[0].shots == 0);
    Bytes b = Encode(NpcAttacks{{{0x1234, 1, true}}});
    b.back() = 4;
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
}

TEST(a_throw_leaving_the_hand_is_its_own_attack)
{
    MsgType t;
    Attack a;
    Bytes start = Encode(Attack{2, 1, false});
    Reader rs(start);
    CHECK(rs.Type(t) && Decode(rs, a) && a.shots == 1 && !a.release);
    Bytes release = Encode(Attack{2, 5, true});
    Reader rr(release);
    CHECK(rr.Type(t) && Decode(rr, a) && a.release && a.shots == 0 && a.playerId == 2);
    Bytes none = Encode(Attack{2, 1, false});
    none[2] = 0;
    Reader rn(none);
    CHECK(rn.Type(t) && !Decode(rn, a));
    Bytes odd = Encode(Attack{2, 1, false});
    odd[3] = 3;
    Reader ro(odd);
    CHECK(ro.Type(t) && !Decode(ro, a));

    coop::Coop host, a1, a2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a1.Join("127.0.0.1", kTestPort, "A"));
    CHECK(a2.Join("127.0.0.1", kTestPort, "B"));
    std::vector<coop::Coop*> all{&host, &a1, &a2};
    CHECK(RunUntil(all, [&] { return a1.Remotes().size() == 2 && a2.Remotes().size() == 2; }));
    a1.Attack(1);
    a1.Attack(0, true);
    std::vector<coop::AttackReport> atHost, atB;
    CHECK(RunUntil(all, [&] {
        for (auto& x : host.TakeAttacks()) atHost.push_back(x);
        for (auto& x : a2.TakeAttacks()) atB.push_back(x);
        return atHost.size() == 2 && atB.size() == 2;
    }));
    CHECK(atHost[0].shots == 1 && !atHost[0].release && atHost[1].release && atHost[1].playerId == a1.MyPlayerId());
    CHECK(atB[1].release && atB[1].playerId == a1.MyPlayerId());
    a2.Stop();
    a1.Stop();
    host.Stop();
}

TEST(a_players_reload_is_shared_and_is_never_a_shot)
{
    MsgType t;
    Attack a;
    Bytes alone = Encode(Attack{2, 0, false, true});
    Reader ra(alone);
    CHECK(ra.Type(t) && Decode(ra, a) && a.reload && !a.release && a.shots == 0 && a.playerId == 2);
    Bytes after = Encode(Attack{2, 3, false, true});
    Reader rb(after);
    CHECK(rb.Type(t) && Decode(rb, a) && a.reload && a.shots == 3);
    Bytes plain = Encode(Attack{2, 1});
    Reader rp(plain);
    CHECK(rp.Type(t) && Decode(rp, a) && !a.reload && a.shots == 1);
    Bytes thrown = Encode(Attack{2, 0, true, true});
    Reader rt(thrown);
    CHECK(rt.Type(t) && Decode(rt, a) && a.release && !a.reload && a.shots == 0);
    Bytes many = Encode(Attack{2, static_cast<uint8_t>(kMaxShots + 1), false, true});
    Reader rm(many);
    CHECK(rm.Type(t) && !Decode(rm, a));
    Bytes flags = Encode(Attack{2, 1, false, true});
    flags[3] = 4;
    Reader rf(flags);
    CHECK(rf.Type(t) && !Decode(rf, a));

    coop::Coop host, a1, a2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a1.Join("127.0.0.1", kTestPort, "A"));
    CHECK(a2.Join("127.0.0.1", kTestPort, "B"));
    std::vector<coop::Coop*> all{&host, &a1, &a2};
    auto stopAll = [&] { a2.Stop(); a1.Stop(); host.Stop(); };
    bool joined = RunUntil(all, [&] { return a1.Remotes().size() == 2 && a2.Remotes().size() == 2; });
    CHECK(joined);
    if (!joined)
        return stopAll();
    a1.Attack(0, false, true);
    a1.Attack(1, false, true);
    a1.Attack(0, true, true);
    host.Attack(0, false, true);
    std::vector<coop::AttackReport> atHost, atB, atA;
    bool arrived = RunUntil(all, [&] {
        for (auto& x : host.TakeAttacks()) atHost.push_back(x);
        for (auto& x : a2.TakeAttacks()) atB.push_back(x);
        for (auto& x : a1.TakeAttacks()) atA.push_back(x);
        return atHost.size() == 3 && atB.size() == 4 && atA.size() == 1;
    });
    CHECK(arrived);
    if (!arrived)
        return stopAll();
    CHECK(atHost[0].reload && atHost[0].shots == 0 && atHost[0].playerId == a1.MyPlayerId());
    CHECK(atHost[1].reload && atHost[1].shots == 1);
    CHECK(atHost[2].release && !atHost[2].reload);
    std::vector<coop::AttackReport> fromA;
    bool hostsReload = false;
    for (auto& x : atB)
    {
        if (x.playerId == a1.MyPlayerId())
            fromA.push_back(x);
        hostsReload = hostsReload || (x.playerId == host.MyPlayerId() && x.reload && x.shots == 0);
    }
    CHECK(hostsReload && fromA.size() == 3);
    CHECK(fromA.size() == 3 && fromA[0].reload && fromA[0].shots == 0 && fromA[1].reload && fromA[1].shots == 1 && !fromA[2].reload);
    CHECK(atA[0].reload && atA[0].shots == 0 && atA[0].playerId == host.MyPlayerId());
    a2.Stop();
    a1.Stop();
    host.Stop();
}

TEST(friends_see_the_hosts_npcs_health_death_idles_and_attacks)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    std::vector<NpcState> npcs{{0x5000, 0, 0, 0, 0, 0, 0, 70, 100, 0x4444, 0x8F216}, {0x5001, 0, 0, 0, 0, kNpcDead, 0, 0, 30, 0},
        {0x5002, 0, 0, 0, 0, kNpcDown | kNpcSitting | coop::Pose::kWeaponOut, 0, 0, 30, 0}};
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return a.Npcs().size() == 3; }));
    const coop::RemoteNpc& alive = a.Npcs().at(0x5000);
    CHECK(!alive.dead && alive.health == 70 && alive.maxHealth == 100 && alive.idle == 0x4444 && alive.weapon == 0x8F216);
    CHECK(a.Npcs().at(0x5001).dead);
    const coop::RemoteNpc& down = a.Npcs().at(0x5002);
    CHECK(down.down && down.sitting && !down.dead && !alive.down && !alive.sitting);
    coop::Pose p;
    CHECK(a.Npcs().at(0x5001).motion.Sample(GetTickCount() + 1000, p) && p.flags == 0);
    CHECK(down.motion.Sample(GetTickCount() + 1000, p) && p.flags == coop::Pose::kWeaponOut);

    npcs[0].health = 20;
    host.SetNpcs(0x777, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return a.Npcs().at(0x5000).health == 20; }));

    host.NpcAttacked(0x5000, 2);
    host.NpcAttacked(0x5000, 1, true);
    host.NpcAttacked(0x9999, 1);
    a.NpcAttacked(0x5000, 1);
    std::vector<NpcAttack> got;
    CHECK(RunUntil({&host, &a}, [&] {
        for (const NpcAttack& x : a.TakeNpcAttacks())
            got.push_back(x);
        return !got.empty();
    }));
    CHECK(got.size() == 1 && got[0].ref == 0x5000 && got[0].shots == 3 && got[0].reload);
    host.NpcAttacked(0x5000, 200);
    got.clear();
    CHECK(RunUntil({&host, &a}, [&] {
        for (const NpcAttack& x : a.TakeNpcAttacks())
            got.push_back(x);
        return !got.empty();
    }));
    CHECK(got.size() == 1 && got[0].shots == kMaxShots);
    a.Stop();
    host.Stop();
}

TEST(lab_reads_a_friends_copy_not_its_switched_off_npc)
{
    CHECK(dev::LabRowFor(false, false) == dev::LabNpcRow::Own);
    CHECK(dev::LabRowFor(false, true) == dev::LabNpcRow::Own);
    // the copy is listed under the host's key; the switched-off one must not overwrite it
    CHECK(dev::LabRowFor(true, true) == dev::LabNpcRow::Skip);
    // copy parked: the NPC is not in this game, not dead
    CHECK(dev::LabRowFor(true, false) == dev::LabNpcRow::NotThere);
}

TEST(lab_channel_answers_tools_line_by_line)
{
    const std::wstring pipeName = L"\\\\.\\pipe\\NVCoopLabTest-" + std::to_wstring(GetCurrentProcessId());
    const wchar_t* name = pipeName.c_str();
    dev::LabChannel lab;
    CHECK(lab.Start(name));
    dev::LabChannel impostor;
    CHECK(!impostor.Start(name));

    std::atomic<bool> done = false;
    std::thread game([&] {
        while (!done)
        {
            uint32_t id;
            std::string line;
            if (lab.TakeCommand(id, line))
            {
                if (line == "trigger")
                    LOG_INFO("Test: the trigger fired");
                lab.Reply(id, "you said: " + line + "\nand more");
            }
            Sleep(2);
        }
    });
    HANDLE tool = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(tool != INVALID_HANDLE_VALUE);
    auto ask = [&](const std::string& line) {
        std::string data = line + "\n", answer;
        DWORD n = 0;
        WriteFile(tool, data.data(), static_cast<DWORD>(data.size()), &n, nullptr);
        char c;
        while (ReadFile(tool, &c, 1, &n, nullptr) && n == 1 && c != '\n')
            answer += c;
        return answer;
    };
    CHECK(ask("status") == "you said: status | and more");
    CHECK(ask(std::string(1500, 'x')) == "refused: line too long");
    CHECK(ask("bad\x01line") == "refused: control characters");
    CHECK(ask("after") == "you said: after | and more");
    CHECK(ask("trigger") == "you said: trigger | and more");
    CHECK(ask("waitfor \"trigger fired\" 2000").rfind("found after ", 0) == 0);
    std::thread later([] { Sleep(200); LOG_INFO("Test: a later line"); });
    std::string waited = ask("waitfor \"a later line\" 5000");
    later.join();
    CHECK(waited.rfind("found after ", 0) == 0 && waited.find("Test: a later line") != std::string::npos);
    CHECK(ask("status") == "you said: status | and more");
    CHECK(ask("waitfor \"trigger fired\" 150").rfind("timed out after ", 0) == 0);
    CHECK(ask("waitfor \"no end 100").find("no closing quote") != std::string::npos);
    CHECK(ask("waitfor x y").find("isn't a number") != std::string::npos);
    CloseHandle(tool);
    LOG_INFO("Test: logged with no tool there");
    tool = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    for (int i = 0; i < 100 && tool == INVALID_HANDLE_VALUE; ++i)
    {
        Sleep(10);
        tool = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    CHECK(tool != INVALID_HANDLE_VALUE);
    CHECK(ask("waitfor \"with no tool there\" 2000").rfind("found after ", 0) == 0);
    CloseHandle(tool);
    done = true;
    game.join();
    lab.Stop();
    CHECK(!lab.Running());
}

TEST(fake_lag_holds_messages_back_in_order)
{
    using Q = LagQueue<int>;
    int v = 0;
    Q off(FakeLag{});
    off.Push(1000, Q::Kind::Unreliable, 7);
    CHECK(off.Pop(1000, v) && v == 7);

    Q slow(FakeLag{100, 0, 0});
    slow.Push(1000, Q::Kind::Reliable, 1);
    CHECK(!slow.Pop(1049, v));
    CHECK(slow.Pop(1050, v) && v == 1);

    Q jittery(FakeLag{100, 80, 0}, 42);
    for (int i = 0; i < 50; ++i)
        jittery.Push(1000 + i, i % 2 ? Q::Kind::Unreliable : Q::Kind::Reliable, i);
    jittery.Push(1050, Q::Kind::Barrier, 999);
    int lastReliable = -1, lastUnreliable = -1, count = 0;
    bool inOrder = true, barrierLast = false;
    for (uint64_t now = 1000; now < 2000; ++now)
        while (jittery.Pop(now, v))
        {
            ++count;
            barrierLast = v == 999;
            if (v == 999)
                continue;
            int& last = v % 2 ? lastUnreliable : lastReliable;
            inOrder = inOrder && v > last;
            last = v;
        }
    CHECK(count == 51 && inOrder && barrierLast);

    Q lossy(FakeLag{100, 0, 100});
    lossy.Push(1000, Q::Kind::Unreliable, 1);
    lossy.Push(1000, Q::Kind::Reliable, 2);
    CHECK(lossy.Size() == 1);
    CHECK(!lossy.Pop(1149, v) && lossy.Pop(1150, v) && v == 2);
}

TEST(fake_lag_switched_on_a_running_queue_keeps_order)
{
    using Q = LagQueue<int>;
    int v = 0;
    Q q(FakeLag{400, 0, 0});
    q.Push(1000, Q::Kind::Reliable, 1);
    q.SetLag(FakeLag{});
    q.Push(1001, Q::Kind::Reliable, 2);
    q.Push(1001, Q::Kind::Unreliable, 3);
    CHECK(q.Pop(1001, v) && v == 3);
    CHECK(!q.Pop(1199, v));
    CHECK(q.Pop(1200, v) && v == 1 && q.Pop(1200, v) && v == 2);
    q.SetLag(FakeLag{100, 0, 0});
    q.Push(2000, Q::Kind::Reliable, 4);
    CHECK(!q.Pop(2049, v) && q.Pop(2050, v) && v == 4);
    q.SetLag(FakeLag{0, 0, 250});
    q.Push(3000, Q::Kind::Unreliable, 5);
    CHECK(q.Size() == 0);
}

TEST(fake_lag_switched_while_playing)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    for (net::FakeLag lag : {net::FakeLag{200, 0, 5}, net::FakeLag{}})
    {
        a.GetSession().SetFakeLag(lag);
        host.Attack(2);
        std::vector<coop::AttackReport> atA;
        CHECK(RunUntil({&host, &a}, [&] {
            for (auto& x : a.TakeAttacks()) atA.push_back(x);
            return !atA.empty();
        }));
        CHECK(atA.size() == 1 && atA[0].shots == 2);
    }
    a.Stop();
    host.Stop();
}

TEST(friends_with_bad_internet_still_join_and_play)
{
    coop::Coop host, a;
    a.GetSession().SetFakeLag({150, 50, 10});
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    host.Attack(2);
    a.Attack(3);
    std::vector<coop::AttackReport> atHost, atA;
    CHECK(RunUntil({&host, &a}, [&] {
        for (auto& x : host.TakeAttacks()) atHost.push_back(x);
        for (auto& x : a.TakeAttacks()) atA.push_back(x);
        return !atHost.empty() && !atA.empty();
    }));
    CHECK(atHost.size() == 1 && atHost[0].shots == 3 && atA.size() == 1 && atA[0].shots == 2);
    a.Stop();
    host.Stop();
}

TEST(players_see_each_other_move)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] { return b.Remotes().size() == 2 && a.Remotes().size() == 2; }));
    CHECK(b.Remotes().count(0) && b.Remotes().at(0).name == "Host");

    host.SetMyPose({5, 10, 20, 30, 1});
    a.SetMyPose({5, -1, -2, -3, 2});
    coop::Pose p;
    auto at = [&](coop::Coop& c, uint8_t id, float x) {
        auto it = c.Remotes().find(id);
        return it != c.Remotes().end() && it->second.motion.Sample(GetTickCount(), p) && p.x == x;
    };
    CHECK(RunUntil({&host, &a, &b}, [&] { return at(b, 0, 10) && at(b, a.MyPlayerId(), -1) && at(host, a.MyPlayerId(), -1); }));

    a.Stop();
    CHECK(RunUntil({&host, &b}, [&] { return b.Remotes().size() == 1; }));
    b.Stop();
    host.Stop();
}

TEST(a_player_who_fell_out_of_the_world_and_was_put_back_moves_nobody)
{
    coop::Coop host, a;
    host.SetTravelCooldownMs(100);
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyPose({5, 0, 0, 7425, 0});
    a.SetMyPose({5, 100, 0, 7425, 0});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    std::vector<coop::Coop*> all{&host, &a};
    CHECK(RunUntil(all, [&] { return a.Remotes().size() == 1 && host.Remotes().size() == 1; }));
    RunUntil(all, [] { return false; }, 200);
    coop::Pose p;
    uint8_t leader = 99;
    for (coop::Coop* one : {&a, &host})   // each falls between the rooms, and the game sets them down at the entrance
    {
        for (float z = 7425; z > 6700; z -= 80)
        {
            one->SetMyPose({5, 1400, -400, z, 0});
            RunUntil(all, [] { return false; }, 40);
        }
        one->SetMyPose({5, 2041, 3928, 7483, 0});
        RunUntil(all, [] { return false; }, 300);
        CHECK(!host.TakeTravel(p, leader) && !a.TakeTravel(p, leader));
    }
    // down the stairs, and then a trip in the same place: that one still takes everyone along
    for (float z = 7425; z > 7125; z -= 15)
    {
        a.SetMyPose({5, 2041, 3928, z, 0});
        RunUntil(all, [] { return false; }, 50);
    }
    CHECK(!host.TakeTravel(p, leader));
    a.SetMyPose({5, 9000, 9000, 7000, 0});
    CHECK(RunUntil(all, [&] { return host.TakeTravel(p, leader) && p.x == 9000; }));
}

TEST(fast_travel_pulls_everyone_a_door_only_its_player)
{
    MsgType t;
    net::Travel m;
    Bytes nowhere = Encode(net::Travel{1, 0, 1, 2, 3, 0});
    Reader r1(nowhere);
    CHECK(r1.Type(t) && t == MsgType::Travel && !Decode(r1, m));
    Bytes ok = Encode(net::Travel{2, 0x1234, 1, 2, 3, 0.5f});
    Reader r2(ok);
    CHECK(r2.Type(t) && Decode(r2, m) && m.playerId == 2 && m.space == 0x1234 && m.z == 3 && m.heading == 0.5f);

    coop::Coop host, a, b;
    host.SetTravelCooldownMs(1000);
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyPose({5, 100, 0, 0, 0});
    b.SetMyPose({12, 0, 0, 0, 0});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    std::vector<coop::Coop*> all{&host, &a, &b};
    coop::Pose p;
    uint8_t leader = 99;
    CHECK(RunUntil(all, [&] { return a.Remotes().size() == 2 && b.Remotes().size() == 2 && b.TakeTravel(p, leader); }));
    CHECK(p.space == 5 && p.x == 0 && leader == coop::kHostPlayerId);
    b.SetMyPose({5, 0, 0, 0, 0});
    RunUntil(all, [] { return false; }, 200);
    CHECK(!host.TakeTravel(p, leader) && !a.TakeTravel(p, leader) && !b.TakeTravel(p, leader));

    host.SetSplitZones(true);
    CHECK(RunUntil(all, [&] { return a.SplitZones() && b.SplitZones(); }));
    net::HeadingTo to;
    CHECK(!host.HeadingOf(a.MyPlayerId(), GetTickCount(), to));
    a.NoteDoorTrip(net::HeadingTo{8, 10, 20}, GetTickCount());
    CHECK(RunUntil(all, [&] { return host.HeadingOf(a.MyPlayerId(), GetTickCount(), to); }));
    CHECK(to.space == 8 && to.x == 10 && to.y == 20 && !host.HeadingOf(b.MyPlayerId(), GetTickCount(), to));
    CHECK(!host.HeadingOf(a.MyPlayerId(), GetTickCount() + 30000, to));   // never went through it
    a.NoteDoorTrip(net::HeadingTo{8, 10, 20}, GetTickCount());
    CHECK(RunUntil(all, [&] { return host.HeadingOf(a.MyPlayerId(), GetTickCount(), to); }));
    a.SetMyPose({8, 10, 10, 0, 0});
    RunUntil(all, [] { return false; }, 300);
    CHECK(!host.HeadingOf(a.MyPlayerId(), GetTickCount(), to));   // there
    CHECK(!host.TakeTravel(p, leader) && !a.TakeTravel(p, leader) && !b.TakeTravel(p, leader));
    a.NoteDoorTrip(5, GetTickCount());
    a.SetMyPose({5, 100, 0, 0, 0});
    RunUntil(all, [] { return false; }, 100);
    CHECK(!host.TakeTravel(p, leader) && !b.TakeTravel(p, leader));
    a.NoteDoorTrip(9, GetTickCount());

    uint8_t idA = a.MyPlayerId();
    a.SetMyPose({7, 50, 50, 0, 0});
    bool hostGoes = false, bGoes = false;
    CHECK(RunUntil(all, [&] {
        if (host.TakeTravel(p, leader)) hostGoes = p.space == 7 && leader == idA;
        if (b.TakeTravel(p, leader)) bGoes = p.space == 7 && p.x == 50 && leader == idA;
        return hostGoes && bGoes;
    }));
    CHECK(!a.TakeTravel(p, leader));

    b.SetMyPose({9, 0, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return b.TakeTravel(p, leader) && p.space == 7 && leader == idA; }));
    host.SetMyPose({7, 60, 50, 0, 0});
    b.SetMyPose({7, 40, 50, 0, 0});
    RunUntil(all, [] { return false; }, 1100);
    CHECK(!host.TakeTravel(p, leader) && !a.TakeTravel(p, leader) && !b.TakeTravel(p, leader));

    host.SetMyPose({7, 20000, 0, 0, 0});
    bool aGoes = false;
    bGoes = false;
    CHECK(RunUntil(all, [&] {
        if (a.TakeTravel(p, leader)) aGoes = p.x == 20000 && leader == coop::kHostPlayerId;
        if (b.TakeTravel(p, leader)) bGoes = p.x == 20000 && leader == coop::kHostPlayerId;
        return aGoes && bGoes;
    }));
    CHECK(!host.TakeTravel(p, leader));

    a.SetMyPose({7, 20000, 0, 0, 0});
    host.SetTravelCooldownMs(0);
    a.ForgetMyPlace();
    RunUntil(all, [] { return false; }, 100);
    a.SetMyPose({3, 0, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return a.TakeTravel(p, leader) && p.space == 7 && p.x == 20000; }));
    CHECK(!host.TakeTravel(p, leader) && !b.TakeTravel(p, leader));

    host.ForgetMyPlace();
    RunUntil(all, [] { return false; }, 100);
    host.SetMyPose({4, 10, 0, 0, 0});
    aGoes = bGoes = false;
    CHECK(RunUntil(all, [&] {
        if (a.TakeTravel(p, leader)) aGoes = p.space == 4;
        if (b.TakeTravel(p, leader)) bGoes = p.space == 4;
        return aGoes && bGoes;
    }));
    b.Stop();
    a.Stop();
    host.Stop();
}

TEST(regroup_message_has_no_contents)
{
    Bytes ok = EncodeRegroup();
    Reader r(ok);
    MsgType t;
    CHECK(r.Type(t) && t == MsgType::Regroup && r.AtEnd());
}

namespace
{
    std::string FakeAnimName(uint16_t id) { return (id & 0xFF) == 3 ? "Forward" : "Idle"; }
}

TEST(inspector_names_movement_flags)
{
    CHECK(dev::MoveFlagNames(0) == "none");
    CHECK(dev::MoveFlagNames(0x201) == "Forward Running");
    CHECK(dev::MoveFlagNames(0x10080) == "0x10080");
}

TEST(inspector_ai_bits_round_trip)
{
    dev::AiBits a{true, false, true, false, 3, 14, -1, 41};
    dev::AiBits b = dev::UnpackAi(dev::PackAi(a));
    CHECK(b.weaponOut && !b.sneaking && b.inCombat && !b.restrained);
    CHECK(b.knocked == 3 && b.sitting == 14 && b.package == -1 && b.procedure == 41);
}

TEST(inspector_logs_changes_but_not_position)
{
    dev::ActorState a;
    a.mover = "NPC";
    a.animsKnown = true;
    dev::ActorState b = a;
    b.x = 500;
    CHECK(dev::Changes(a, b, FakeAnimName).empty());
    b.flags = 0x201;
    b.anims[0] = 0x0D03;
    auto lines = dev::Changes(a, b, FakeAnimName);
    CHECK(lines.size() == 2);
    CHECK(lines.size() == 2 && lines[0].find("Forward Running") != std::string::npos);
    CHECK(lines.size() == 2 && lines[1].find("layer 0: Forward (0x0D03)") != std::string::npos);
}

TEST(inspector_measures_speed)
{
    dev::ActorState a, b;
    b.x = 300;
    b.y = 400;
    CHECK(dev::Motion(a, b, 500).find("speed 1000 units/s") != std::string::npos);
    b.space = 7;
    CHECK(dev::Motion(a, b, 500).find("speed") == std::string::npos);
}

TEST(puppet_runs_forward_with_its_player)
{
    coop::Steer steer;
    uint32_t f = steer.Flags({0, 0, 0, 0, 0, 340, 0, 0x201});
    CHECK(f == (0x200 | 0x1));
}

// A player runs round the top of the Novac motel's stairs and back along the balcony, their character some way behind.
// How far the character gets from the way they went, and how often its legs switch direction.
static float FurthestFromTheWay(bool trail, float behind, int* switches = nullptr)
{
    const std::vector<std::pair<float, float>> way = {{23030.f, -31204.f}, {22988.f, -31366.f}, {22928.f, -31506.f},
        {22882.f, -31556.f}, {22825.f, -31556.f}, {22790.f, -31406.f}, {22829.f, -31330.f}, {22897.f, -31150.f}};
    constexpr float kSpeed = 340, kFrame = 0.016f;
    std::vector<std::pair<float, float>> been;
    for (size_t i = 0; i + 1 < way.size(); ++i)
    {
        float dx = way[i + 1].first - way[i].first, dy = way[i + 1].second - way[i].second, d = std::hypot(dx, dy);
        for (float at = 0; at < d; at += kSpeed * kFrame)
            been.push_back({way[i].first + dx * at / d, way[i].second + dy * at / d});
    }
    coop::Trail t;
    coop::Steer steer;
    float x = been[0].first, y = been[0].second, most = 0, vx = 0, vy = 0;
    uint32_t legs = 0;
    size_t late = static_cast<size_t>(behind / (kSpeed * kFrame));
    for (size_t i = 1; i < been.size(); ++i)
    {
        auto [px, py] = been[i];
        vx = (px - been[i - 1].first) / kFrame;
        vy = (py - been[i - 1].second) / kFrame;
        float heading = std::atan2(vx, vy);
        t.Player(px, py, 7000);
        if (i < late)
            continue;
        coop::Steer::Input in{x, y, px, py, vx, vy, heading, 0x201};
        coop::Trail::Aim aim{};
        bool follow = trail && t.Follow(x, y, 7000, aim);
        if (trail)
            in.heading = heading = t.Heading(heading, vx, vy, follow ? &aim : nullptr, false, static_cast<uint32_t>(i * 16));
        if (follow)
            in = {x, y, x + aim.x * aim.left, y + aim.y * aim.left, aim.x * kSpeed, aim.y * kSpeed, heading, 0x201};
        uint32_t f = steer.Flags(in);
        if (switches && legs && (f & 0xF) != legs)
            ++*switches;
        legs = f & 0xF;
        float forward = ((f & 1) ? 1.f : 0.f) - ((f & 2) ? 1.f : 0.f), right = ((f & 8) ? 1.f : 0.f) - ((f & 4) ? 1.f : 0.f);
        if (float n = std::hypot(forward, right); n > 0)
        {
            x += (std::sin(heading) * forward + std::cos(heading) * right) / n * kSpeed * kFrame;
            y += (std::cos(heading) * forward - std::sin(heading) * right) / n * kSpeed * kFrame;
        }
        float off = 1e9f;
        for (auto [bx, by] : been)
            off = (std::min)(off, std::hypot(bx - x, by - y));
        most = (std::max)(most, off);
    }
    return most;
}

TEST(trail_keeps_a_character_on_the_stairs_where_the_way_doubles_back)
{
    float straight = FurthestFromTheWay(false, 110), along = FurthestFromTheWay(true, 110);
    std::printf("off the way round the stairs: straight %.0f, along the trail %.0f\n", straight, along);
    CHECK(along < 25);
    CHECK(along < straight);
    for (float behind : {70.f, 110.f, 170.f})
    {
        int before = 0, switches = 0;
        FurthestFromTheWay(false, behind, &before);
        CHECK(FurthestFromTheWay(true, behind, &switches) < 25);
        std::printf("%.0f behind: legs switch direction %d times, straight %d\n", behind, switches, before);
        CHECK(switches <= before);
    }
    CHECK(FurthestFromTheWay(true, 50) < FurthestFromTheWay(false, 50));
}

TEST(trail_leads_straight_on_a_straight_walk)
{
    coop::Trail t;
    coop::Trail::Aim aim{};
    CHECK(!t.Follow(0, 0, 0, aim));
    for (int y = 0; y <= 200; y += 5)
        t.Player(0, static_cast<float>(y), 0);
    CHECK(t.Follow(0, 100, 0, aim));
    CHECK(std::fabs(aim.x) < 0.01f && aim.y > 0.99f);
    CHECK(std::fabs(aim.left - 100) < 1);
    CHECK(!t.Follow(0, 180, 0, aim));   // close behind: straight at the player
}

TEST(trail_is_not_followed_from_afar_or_from_another_floor)
{
    coop::Trail t;
    coop::Trail::Aim aim{};
    for (int y = 0; y <= 200; y += 5)
        t.Player(0, static_cast<float>(y), 0);
    CHECK(!t.Follow(150, 50, 0, aim));
    CHECK(!t.Follow(0, 50, -250, aim));
    CHECK(t.Follow(0, 50, 0, aim));
    t.Player(2000, 0, 0);   // a door or a fast trip: no walk
    CHECK(!t.Follow(0, 50, 0, aim));
}

TEST(trail_knows_stairs)
{
    coop::Trail flat, stairs;
    for (int i = 0; i <= 200; i += 5)
    {
        flat.Player(0, static_cast<float>(i), 0);
        stairs.Player(0, static_cast<float>(i), i * 0.8f);
    }
    CHECK(!flat.OnStairs());
    CHECK(stairs.OnStairs());
}

TEST(puppet_moves_at_its_players_own_gait)
{
    coop::Steer walk;
    CHECK(walk.Flags({0, 0, 0, 70, 0, 90, 0, 0x101}) == (0x100 | 0x1));
    coop::Steer behind;
    CHECK(behind.Flags({0, 0, 0, 150, 0, 90, 0, 0x101}) == (0x200 | 0x1));
    coop::Steer stop;
    CHECK(stop.Flags({0, 0, 0, 0, 0, 340, 0, 0x201}) & 0x1);
    CHECK(!(stop.Flags({0, 0, 0, 10, 0, 0, 0, 0x200}) & 0xF));
    CHECK(stop.Flags({0, 0, 0, 60, 0, 0, 0, 0x200}) == (0x100 | 0x1));
    CHECK(stop.Flags({0, 0, 0, 20, 0, 0, 0, 0x200}) == (0x100 | 0x1));
    CHECK(!(stop.Flags({0, 0, 0, 10, 0, 0, 0, 0x200}) & 0xF));
    coop::Steer wall;
    CHECK(wall.Flags({0, 0, 0, 0, 0, 0, 0, 0x209}) == (0x200 | 0x1 | 0x8));
}

TEST(puppet_strafes_and_backs_up_facing_their_way)
{
    coop::Steer steer;
    CHECK(steer.Flags({0, 0, 0, 0, 90, 0, 0, 0}) == (0x100 | 0x8));
    coop::Steer back;
    CHECK(back.Flags({0, 0, 0, 0, -340, 0, 1.5707963f, 0}) == (0x200 | 0x2));
    coop::Steer diagonal;
    CHECK(diagonal.Flags({0, 0, 0, 0, 240, 240, 0, 0}) == (0x200 | 0x1 | 0x8));
}

TEST(puppet_walks_back_onto_its_spot)
{
    coop::Steer steer;
    CHECK(steer.Flags({0, 0, 0, 60, 0, 0, 0, 0}) == (0x100 | 0x1));
    coop::Steer still;
    CHECK(still.Flags({0, 0, 0, 5, 0, 0, 0, 0x20}) == (0x100 | 0x20));
}

TEST(puppet_does_not_flicker_between_walk_and_run)
{
    coop::Steer steer;
    CHECK(steer.Flags({0, 0, 0, 0, 0, 230, 0, 0}) & 0x200);
    CHECK(steer.Flags({0, 0, 0, 0, 0, 200, 0, 0}) & 0x200);
    CHECK(steer.Flags({0, 0, 0, 0, 0, 170, 0, 0}) & 0x100);
    CHECK(steer.Flags({0, 0, 0, 0, 0, 200, 0, 0}) & 0x100);
    CHECK(steer.Flags({0, 0, 0, 0, 0, 30, 0, 0}) & 0x1);
    CHECK(!(steer.Flags({0, 0, 0, 0, 0, 10, 0, 0}) & 0xF));
    CHECK(!(steer.Flags({0, 0, 0, 0, 0, 30, 0, 0}) & 0xF));
}

TEST(puppet_copies_sneaking_but_not_their_keys)
{
    coop::Steer steer;
    uint32_t f = steer.Flags({0, 0, 0, 0, 0, 90, 0, 0x400 | 0x8 | 0x40});
    CHECK(f == (0x400 | 0x100 | 0x1));
}

// one call every 16 ms from `from`; how many times it says to put it back, and when first
static int FloorPutBacks(coop::FloorCheck& c, float z, float want, float behind, uint32_t from, uint32_t forMs,
    uint32_t* first = nullptr)
{
    int n = 0;
    for (uint32_t t = 0; t <= forMs; t += 16)
        if (c.PutBack(z, want, behind, from + t) && n++ == 0 && first)
            *first = t;
    return n;
}

TEST(character_right_under_its_player_is_put_back_on_their_floor)
{
    coop::FloorCheck below, above;
    uint32_t first = 0;
    CHECK(FloorPutBacks(below, 6985, 7233, 0, 1000, 700, &first) == 1 && first >= 500 && first < 550);
    CHECK(FloorPutBacks(above, 7233, 6985, 30, 1000, 700) == 1);
}

TEST(character_behind_on_the_stairs_is_left_to_walk)
{
    coop::FloorCheck stairs, jump;
    CHECK(FloorPutBacks(stairs, 7065, 7146, 100, 1000, 10000) == 0);
    CHECK(FloorPutBacks(stairs, 7000, 7150, 180, 11016, 1200) == 0);
    CHECK(FloorPutBacks(jump, 7000, 7110, 0, 1000, 400) == 0);
    CHECK(FloorPutBacks(jump, 7000, 7000, 0, 1416, 5000) == 0);
}

TEST(character_a_floor_below_and_blocked_there_is_put_back_too)
{
    coop::FloorCheck c;
    uint32_t first = 0;
    CHECK(FloorPutBacks(c, 6985, 7233, 170, 1000, 1700, &first) == 1 && first >= 1500);
}

TEST(character_that_will_not_stay_up_is_put_back_less_and_less)
{
    coop::FloorCheck c;
    int n = FloorPutBacks(c, 6985, 7233, 0, 1000, 30000);
    CHECK(n >= 4 && n <= 7);
    CHECK(FloorPutBacks(c, 7233, 7233, 0, 31016, 4000) == 0);
    uint32_t first = 0;
    CHECK(FloorPutBacks(c, 6985, 7233, 0, 35032, 600, &first) == 1 && first < 550);
}

TEST(character_not_looked_at_for_a_while_starts_afresh)
{
    coop::FloorCheck c;
    CHECK(!c.PutBack(6985, 7233, 0, 1000));
    CHECK(!c.PutBack(6985, 7233, 0, 9000));
    CHECK(FloorPutBacks(c, 6985, 7233, 0, 0xFFFFFF00u, 700) == 1);
}

TEST(players_a_floor_apart_are_not_in_each_others_way)
{
    CHECK(coop::SameFloor(6985, 7040));
    CHECK(!coop::SameFloor(6985, 7233));
}

TEST(puppet_jump_flag_is_not_copied_to_its_legs)
{
    coop::Steer steer;
    CHECK(!(steer.Flags({0, 0, 0, 0, 0, 0, 0, 0x1000}) & 0x1000));
}

#ifdef _MSC_VER
static void InvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t)
{
    std::fprintf(stderr, "\nThe C++ runtime found a bad parameter: the run stops\n");
    std::_Exit(3);
}

static int RuntimeReport(int type, char* message, int*)
{
    if (type == _CRT_WARN)
        return FALSE;
    std::fprintf(stderr, "%s\nThe C++ runtime found a bad index, iterator or parameter: the run stops\n",
        message ? message : "");
    std::_Exit(3);
}
#endif

int main(int argc, char** argv)
{
#ifdef _MSC_VER
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, RuntimeReport);
    _set_invalid_parameter_handler(InvalidParameter);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::strcmp(argv[1], "--dialog-check") == 0)
    {
        std::vector<int> none;
        volatile size_t i = 1;
        return none[i];
    }
    // --part <n> <of>: every <of>th test from the <n>th, so that several processes can share the run;
    // --only <text>: the tests with that in their name
    size_t part = 0, of = 1, index = 0;
    const char* only = "";
    if (argc > 3 && std::strcmp(argv[1], "--part") == 0)
    {
        part = std::strtoul(argv[2], nullptr, 10) - 1;
        of = std::strtoul(argv[3], nullptr, 10);
    }
    else if (argc > 2 && std::strcmp(argv[1], "--only") == 0)
        only = argv[2];
    if (of == 0 || part >= of)
    {
        std::printf("--part <n> <of>: n from 1 to of\n");
        return 2;
    }
    net::SetLoopbackOnly(true);
    SocketWatch sockets;
    std::string failedTests;
    size_t ran = 0;
    for (auto& t : Tests())
    {
        if (index++ % of != part || !std::strstr(t.name, only))
            continue;
        ++ran;
        int before = g_failures;
        t.run();
        for (const std::string& s : sockets.TakeOpen())
        {
            std::printf("  FAILED: socket open to other PCs: %s\n", s.c_str());
            ++g_failures;
        }
        std::printf("%s %s\n", g_failures == before ? "ok  " : "FAIL", t.name);
        if (g_failures != before)
            failedTests += (failedTests.empty() ? "" : ", ") + std::string(t.name);
    }
    sockets.Stop();
    std::printf("\nSockets seen on 127.0.0.1: %zu\n", sockets.OnLoopback());
    if (!ran)
    {
        std::printf("\nNo such tests\n");
        return 2;
    }
    if (g_failures)
        std::printf("\n%d check(s) failed in: %s\n", g_failures, failedTests.c_str());
    else
        std::printf("\nAll tests passed\n");
    return g_failures ? 1 : 0;
}

TEST(split_zones_off_a_door_takes_the_group)
{
    net::SplitZonesOn m;
    Bytes on = Encode(net::SplitZonesOn{true});
    Reader r1(on);
    MsgType t;
    CHECK(r1.Type(t) && t == MsgType::SplitZones && Decode(r1, m) && m.on);
    net::Writer w(MsgType::SplitZones);
    w.U8(2);
    Bytes odd = w.Take();
    Reader r2(odd);
    CHECK(r2.Type(t) && !Decode(r2, m));

    coop::Coop host, a;
    host.SetTravelCooldownMs(100);
    CHECK(host.Host(kTestPort, "Host"));
    host.SetSplitZones(true);
    CHECK(!a.SplitZones());
    host.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyPose({5, 100, 0, 0, 0});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    std::vector<coop::Coop*> all{&host, &a};
    CHECK(RunUntil(all, [&] { return a.Remotes().size() == 1 && a.SplitZones(); }));
    coop::Pose p;
    uint8_t leader = 99;
    RunUntil(all, [] { return false; }, 200);
    host.TakeTravel(p, leader);
    a.TakeTravel(p, leader);

    host.SetSplitZones(false);
    CHECK(RunUntil(all, [&] { return !a.SplitZones(); }));
    a.NoteDoorTrip(8, GetTickCount());
    a.SetMyPose({8, 10, 10, 0, 0});
    uint8_t idA = a.MyPlayerId();
    CHECK(RunUntil(all, [&] { return host.TakeTravel(p, leader) && p.space == 8 && leader == idA; }));
    host.SetMyPose({8, 20, 10, 0, 0});
    RunUntil(all, [] { return false; }, 200);

    host.NoteDoorTrip(5, GetTickCount());
    host.SetMyPose({5, 0, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return a.TakeTravel(p, leader) && p.space == 5 && leader == coop::kHostPlayerId; }));
    a.Stop();
    host.Stop();
}

TEST(door_messages_round_trip_and_checks)
{
    auto decodes = [](const DoorStates& in, DoorStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::DoorStates && Decode(r, out);
    };
    DoorStates in{{{0x1062AC, kDoorOpen, 0}, {0x109040, kDoorLocked, 255}}};
    DoorStates out;
    CHECK(decodes(in, out) && out.doors.size() == 2 && out.doors[0] == in.doors[0] && out.doors[1] == in.doors[1]);

    CHECK(!decodes(DoorStates{}, out));
    for (int i = 0; i < 4; ++i)
    {
        DoorStates m = in;
        if (i == 0) m.doors[1].ref = m.doors[0].ref;
        if (i == 1) m.doors[1].ref = 0;
        if (i == 2) m.doors[1].ref = 0xFF000801;
        if (i == 3) m.doors[1].flags = 4;
        CHECK(!decodes(m, out));
    }
    DoorStates many;
    for (uint32_t i = 0; i < kMaxDoorsPerMessage + 5; ++i)
        many.doors.push_back({0x1000 + i, 0, 0});
    CHECK(decodes(many, out) && out.doors.size() == kMaxDoorsPerMessage);

    Bytes b = EncodeDoorUse({0x1062AC, kDoorOpen, 0});
    Reader r(b);
    MsgType t;
    DoorState use;
    CHECK(r.Type(t) && t == MsgType::DoorUse && DecodeDoorUse(r, use) && use.ref == 0x1062AC && use.flags == kDoorOpen);
    b.push_back(0);
    Reader extra(b);
    CHECK(extra.Type(t) && !DecodeDoorUse(extra, use));
}

TEST(a_door_shares_neither_an_open_flag_that_leads_away_nor_an_old_level)
{
    using coop::SharedDoor;
    const uint32_t door = 0xE7A1A;
    CHECK(SharedDoor(door, true, false, false, 0) == (DoorState{door, kDoorOpen, 0}));
    CHECK(SharedDoor(door, true, true, false, 0) == (DoorState{door, 0, 0}));
    CHECK(SharedDoor(door, true, true, true, 50) == (DoorState{door, kDoorLocked, 50}));
    CHECK(SharedDoor(door, false, false, false, 25) == (DoorState{door, 0, 0}));

    // the host's door never had a lock; ours was locked once and keeps the level: nothing to put right
    coop::FriendDoors doors;
    std::vector<DoorState> uses;
    doors.Heard(SharedDoor(door, false, true, false, 0));
    for (uint32_t now = 1000; now < 5000; now += 250)
        CHECK(doors.Observe(now, {coop::LocalDoor{SharedDoor(door, true, true, false, 25), true}}, uses).empty());
    CHECK(uses.empty());
}

TEST(a_group_a_script_plays_every_frame_counts_once_in_two_seconds)
{
    coop::HostObjects h;
    const uint32_t sign = 0xE58C2, other = 0xE58C0;
    int counted = 0;
    for (uint32_t now = 1000; now < 1000 + 5 * coop::kRepeatedPlayMs; now += 16)
        counted += h.RepeatedPlay(sign, false, 6, true, now) ? 0 : 1;
    CHECK(counted == 5);
    // another object, another group, and going back to the first group all count at once
    CHECK(!h.RepeatedPlay(other, false, 6, true, 20000));
    CHECK(!h.RepeatedPlay(other, false, 7, true, 20016));
    CHECK(!h.RepeatedPlay(other, false, 6, true, 20032));
    CHECK(h.RepeatedPlay(other, false, 6, true, 20048));
    // so does the same group on an object destroyed since, or played from its start
    CHECK(!h.RepeatedPlay(other, true, 6, true, 20064));
    CHECK(!h.RepeatedPlay(other, true, 6, false, 20080));
    h.Clear();
    CHECK(!h.RepeatedPlay(other, true, 6, false, 20096));
}

TEST(friend_doors_follow_the_host_and_send_own_uses)
{
    using coop::LocalDoor;
    coop::FriendDoors doors;
    std::vector<DoorState> uses;
    const DoorState closed{0x1062AC, 0, 0}, open{0x1062AC, kDoorOpen, 0};
    uint32_t now = 1000;

    doors.Heard(open);
    auto fixes = doors.Observe(now, {LocalDoor{closed, true}}, uses);
    CHECK(fixes.size() == 1 && fixes[0] == open && uses.empty());
    fixes = doors.Observe(now += 250, {LocalDoor{open, true}}, uses);
    CHECK(fixes.empty() && uses.empty());

    fixes = doors.Observe(now += 250, {LocalDoor{closed, true}}, uses);
    CHECK(fixes.empty() && uses.size() == 1 && uses[0] == closed);
    uses.clear();
    fixes = doors.Observe(now += 250, {LocalDoor{closed, true}}, uses);
    CHECK(fixes.empty() && uses.empty());
    doors.Heard(closed);
    fixes = doors.Observe(now += 250, {LocalDoor{closed, true}}, uses);
    CHECK(fixes.empty() && uses.empty());

    doors.Observe(now += 250, {LocalDoor{open, true}}, uses);
    CHECK(uses.size() == 1);
    uses.clear();
    fixes = doors.Observe(now += coop::kDoorUseWaitMs, {LocalDoor{open, true}}, uses);
    CHECK(fixes.size() == 1 && fixes[0] == closed && uses.empty());

    doors.Observe(now += 250, {LocalDoor{closed, false}}, uses);
    fixes = doors.Observe(now += 250, {LocalDoor{open, false}}, uses);
    CHECK(fixes.size() == 1 && fixes[0] == closed && uses.empty());

    doors.Observe(now += 250, {}, uses);
    CHECK(doors.Known() == 0);

    // our player opens it and the door pushes them out of reach before the next look: still our use
    doors.Heard(closed);
    doors.Observe(now += 250, {LocalDoor{closed, true}}, uses);
    fixes = doors.Observe(now += 250, {LocalDoor{open, false}}, uses);
    CHECK(fixes.empty() && uses.size() == 1 && uses[0] == open);
    uses.clear();
    // out of reach at both looks: not ours
    fixes = doors.Observe(now += coop::kDoorUseWaitMs, {LocalDoor{closed, false}}, uses);
    fixes = doors.Observe(now += 250, {LocalDoor{open, false}}, uses);
    CHECK(fixes.size() == 1 && fixes[0] == closed && uses.empty());
}

TEST(doors_reach_friends_and_door_uses_reach_the_host)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));

    const DoorState closed{0x1062AC, 0, 0}, open{0x1062AC, kDoorOpen, 0}, unlocked{0x15EFB7, 0, 25};
    host.SetDoors({open, unlocked});
    std::vector<DoorState> fixes;
    CHECK(RunUntil({&host, &buddy}, [&] {
        fixes = buddy.ObserveDoors(GetTickCount(), {{closed, true}, {unlocked, true}});
        return !fixes.empty();
    }));
    CHECK(fixes.size() == 1 && fixes[0] == open);

    const DoorState locked{0x15EFB7, kDoorLocked, 25};
    buddy.ObserveDoors(GetTickCount(), {{open, true}, {unlocked, true}});
    buddy.ObserveDoors(GetTickCount(), {{open, true}, {locked, true}});
    std::vector<DoorState> asked;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (const coop::Coop::DoorUseFrom& d : host.TakeDoorUses())
            asked.push_back(d.door);
        return !asked.empty();
    }));
    CHECK(asked.size() == 1 && asked[0] == locked);
    buddy.Stop();
    host.Stop();
}

TEST(item_screen_waits_for_the_hosts_contents)
{
    using coop::ItemScreen;
    using Do = ItemScreen::Do;
    ItemScreen s;
    CHECK(!s.Busy() && s.Step(0, false, 0) == Do::Nothing);
    // one question to the host however often the game asks, then the copy is matched, then the screen may open
    CHECK(!s.MayOpen(0xA, 3, 1000) && s.Busy() && s.Ref() == 0xA && s.Mode() == 3);
    CHECK(s.Step(1000, false, 0) == Do::AskHost);
    CHECK(!s.MayOpen(0xA, 3, 1016) && s.Step(1016, false, 0) == Do::Nothing);
    CHECK(s.Step(1100, true, 0) == Do::Match);
    CHECK(s.MayOpen(0xA, 3, 1116) && !s.MayOpen(0xB, 3, 1116));
    // that other one took its place
    CHECK(s.Ref() == 0xB && s.Step(1120, true, 0) == Do::AskHost);   // an answer from before the question is no answer
    CHECK(s.Step(1130, true, 0) == Do::Match);
    // we open it, once
    CHECK(s.Step(1140, true, 0) == Do::Open && s.Step(1150, true, 0) == Do::Nothing && s.Busy());
    CHECK(s.Step(1160, true, 0xB) == Do::Nothing && !s.Busy());

    // no answer: given up once; asking again starts afresh
    CHECK(!s.MayOpen(0xA, 2, 2000) && s.Step(2000, false, 0) == Do::AskHost);
    CHECK(s.Step(2000 + ItemScreen::kAnswerMs - 1, false, 0) == Do::Nothing);
    CHECK(s.Step(2000 + ItemScreen::kAnswerMs, false, 0) == Do::GiveUp && !s.Busy());
    CHECK(s.Step(5010, true, 0) == Do::Nothing && !s.MayOpen(0xA, 2, 5900) && s.Busy());

    // matched, but the screen never opens
    CHECK(s.Step(6000, false, 0) == Do::AskHost && s.Step(6010, true, 0) == Do::Match);
    CHECK(s.Step(6020, true, 0) == Do::Open && s.Step(6010 + ItemScreen::kOpenMs, true, 0) == Do::Drop && !s.Busy());
}

TEST(friend_container_answered_only_by_the_host_after_our_changes)
{
    coop::FriendContainer c;
    std::vector<ContainerChange> sent;
    CHECK(!c.Answered());
    c.View(0xA, false);
    CHECK(!c.Answered());
    c.Heard({0xB, 0, {{1, 2}}});
    CHECK(!c.Answered());
    c.Heard({0xA, 0, {{1, 2}}});
    CHECK(c.Answered());
    CHECK(c.Look({{1, 1}}, sent, true).size() == 1 && sent.empty() && !c.Answered());
    c.Settle({{1, 2}});
    // our moves on the open screen are sent; what changes in the host's game meanwhile is told, not a move of ours
    c.View(0xA, true);
    c.Look({{1, 2}, {7, 1}}, sent, false);
    CHECK(sent.size() == 1 && sent[0].ref == 0xA && sent[0].change.item == 7 && sent[0].change.count == 1);
    c.Heard({0xA, 0, {{1, 2}}});
    CHECK(!c.Answered());
    c.Closing({{1, 1}, {7, 1}}, sent);
    CHECK(sent.size() == 2 && sent[1].change.item == 1 && sent[1].change.count == -1);
    // a fresh view asks afresh
    c.View(0, false);
    c.View(0xA, false);
    CHECK(!c.Answered());
}

TEST(scripted_holds_end_with_the_session)
{
    using Kind = PlayerCommandKind;
    auto command = [](Kind kind, uint32_t form, uint8_t flags) {
        PlayerCommand c;
        c.kind = kind;
        c.form = form;
        c.flags = flags;
        return c;
    };
    coop::ScriptedHolds h;
    CHECK(!h.Any() && h.GiveBack().empty());
    h.Done(command(Kind::AddItem, 0xF, 0));
    CHECK(!h.Any());
    h.Done(command(Kind::DisableControls, 0, 0x4B));
    h.Done(command(Kind::EnableControls, 0, 0x03));
    h.Done(command(Kind::AddImageSpaceModifier, 0xA1, 0));
    h.Done(command(Kind::AddImageSpaceModifier, 0xA2, 0));
    h.Done(command(Kind::RemoveImageSpaceModifier, 0xA1, 0));
    h.Done(command(Kind::AddPlayerPackage, 0xB1, 0));
    std::vector<PlayerCommand> back = h.GiveBack();
    CHECK(back.size() == 3 && back[0].kind == Kind::RemovePlayerPackage);
    CHECK(back[1].kind == Kind::RemoveImageSpaceModifier && back[1].form == 0xA2);
    CHECK(back[2].kind == Kind::EnableControls && back[2].flags == 0x48);
    CHECK(!h.Any() && h.GiveBack().empty());
    // all ended by the host's own scripts: nothing to give back
    h.Done(command(Kind::DisableControls, 0, 0x7F));
    h.Done(command(Kind::EnableControls, 0, 0x7F));
    CHECK(!h.Any());
}

TEST(older_saves_are_told_by_age)
{
    CHECK(!coop::OlderSave(10, 10) && !coop::OlderSave(8, 10) && !coop::OlderSave(10 + coop::kSaveAgeSlack, 10));
    CHECK(coop::OlderSave(11 + coop::kSaveAgeSlack, 10) && coop::OlderSave(90000, 0));
    CHECK(!coop::OlderSave(kNoSaveAge, 10) && !coop::OlderSave(90000, kNoSaveAge));
    CHECK(coop::SecondsSince(100, 50) == 0 && coop::SecondsSince(0, 30000000) == 3);
    CHECK(coop::SecondsSince(0, UINT64_MAX) != kNoSaveAge);
    for (uint32_t age : {0u, 77u, kNoSaveAge})
    {
        Bytes b = Encode(SaveOrder{true, "Quicksave", age});
        Reader r(b);
        MsgType t;
        SaveOrder o;
        CHECK(r.Type(t) && t == MsgType::SaveOrder && Decode(r, o) && o.load && o.name == "Quicksave" && o.age == age);
    }
}

TEST(container_messages_round_trip_and_checks)
{
    ContainerContents in{0x1062A9, 7, {{0x103B1B, 5}, {0x15169, 2}}};
    Bytes b = Encode(in);
    Reader r(b);
    MsgType t;
    ContainerContents out;
    CHECK(r.Type(t) && t == MsgType::ContainerContents && Decode(r, out) && out.ref == in.ref && out.seen == 7 &&
        out.items == in.items);
    auto decodes = [](const ContainerContents& m) {
        Bytes b = Encode(m);
        Reader r(b);
        MsgType t;
        ContainerContents out;
        return r.Type(t) && Decode(r, out);
    };
    CHECK((decodes(ContainerContents{0x1062A9, 0, {}})));
    for (int i = 0; i < 5; ++i)
    {
        ContainerContents m = in;
        if (i == 0) m.ref = 0;
        if (i == 1) m.items[1].item = m.items[0].item;
        if (i == 2) m.items[1].count = 0;
        if (i == 3) m.items[1].count = -2;
        if (i == 4) m.items[1].item = 0;
        CHECK(!decodes(m));
    }

    auto change = [](const ContainerChange& m, ContainerChange& out) {
        Bytes b = Encode(m);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::ContainerChange && Decode(r, out);
    };
    ContainerChange c;
    CHECK((change({0x1062A9, 3, {0x15169, -2}}, c) && c.ref == 0x1062A9 && c.seq == 3 && c.change.count == -2));
    CHECK((!change({0x1062A9, 3, {0x15169, 0}}, c)));
    CHECK((!change({0x1062A9, 3, {0x15169, kMaxItemCount + 1}}, c)));
    CHECK((!change({0x14, 3, {0x15169, 1}}, c)));

    Bytes v = EncodeContainerView(0);
    Reader rv(v);
    uint32_t ref = 1;
    CHECK(rv.Type(t) && t == MsgType::ContainerView && DecodeContainerView(rv, ref) && ref == 0);
    Bytes f = EncodeItemRefund({0x15169, -1});
    Reader rf(f);
    ItemCount refund;
    CHECK(rf.Type(t) && t == MsgType::ItemRefund && DecodeItemRefund(rf, refund) && refund.count == -1);
    Bytes z = EncodeItemRefund({0x15169, 0});
    Reader rz(z);
    CHECK(rz.Type(t) && !DecodeItemRefund(rz, refund));
}

TEST(friend_container_waits_for_the_host_to_see_its_changes)
{
    coop::FriendContainer box;
    std::vector<ContainerChange> changes;
    const std::vector<ItemCount> start{{0x103B1B, 5}, {0x15169, 2}};

    CHECK(box.View(0x1062A9) && !box.View(0x1062A9));
    CHECK(box.Look(start, changes).empty() && changes.empty());
    box.Heard({0x1062A9, 0, {{0x15169, 3}}});
    auto fixes = box.Look(start, changes);
    CHECK((changes.empty() && fixes == (std::vector<ItemCount>{{0x15169, 1}, {0x103B1B, -5}}) ||
        fixes == (std::vector<ItemCount>{{0x103B1B, -5}, {0x15169, 1}})));
    const std::vector<ItemCount> matched{{0x15169, 3}};
    box.Settle(matched);

    const std::vector<ItemCount> took{{0x15169, 1}};
    CHECK(box.Look(took, changes).empty());
    CHECK((changes.size() == 1 && changes[0].seq == 1 && changes[0].change == ItemCount{0x15169, -2}));
    changes.clear();
    box.Heard({0x1062A9, 0, {{0x15169, 3}}});
    CHECK(box.Look(took, changes).empty() && changes.empty());
    box.Heard({0x1062A9, 1, {{0x15169, 1}}});
    CHECK(box.Look(took, changes).empty() && changes.empty());

    const std::vector<ItemCount> put{{0x15169, 2}};
    box.Look(put, changes);
    CHECK((changes.size() == 1 && changes[0].seq == 2 && changes[0].change == ItemCount{0x15169, 1}));
    box.Heard({0x1062A9, 2, {{0x15169, 1}}});
    fixes = box.Look(put, changes);
    CHECK((fixes == (std::vector<ItemCount>{{0x15169, -1}})));

    CHECK(box.View(0));
    box.Heard({0x1062A9, 2, {}});
    CHECK(box.Look(put, changes).size() == 0);
}

TEST(friend_container_given_the_hosts_contents_is_not_our_move)
{
    // the screen closes to match the host's box, the box is given the host's contents, then the close is read: the
    // host's own put must not come back as ours
    coop::FriendContainer box;
    std::vector<ContainerChange> changes;
    const std::vector<ItemCount> one{{0xCCEF2, 1}}, three{{0xCCEF2, 3}};
    box.View(0xE3426);
    box.Look(one, changes);
    box.SettleWatched(0xE3426, three);
    box.Closing(three, changes);
    CHECK(changes.empty());
}

TEST(friend_container_is_matched_while_only_aimed_at)
{
    coop::FriendContainer box;
    std::vector<ContainerChange> changes;
    const std::vector<ItemCount> ours{{0x103B1B, 5}};
    CHECK(box.View(0x1062A9, false));
    CHECK(box.Look(ours, changes).empty());
    box.Heard({0x1062A9, 0, {{0x15169, 3}}});
    auto fixes = box.Look(ours, changes);
    CHECK(fixes.size() == 2 && changes.empty());
    const std::vector<ItemCount> matched{{0x15169, 3}};
    box.Settle(matched);
    const std::vector<ItemCount> other{{0x15169, 2}};
    CHECK(box.Look(other, changes).empty() && changes.empty());
    CHECK(!box.View(0x1062A9, true));
    const std::vector<ItemCount> took{{0x15169, 1}};
    box.Look(took, changes);
    CHECK((changes.size() == 1 && changes[0].change == ItemCount{0x15169, -1}));
}

TEST(friend_container_counts_takes_made_just_before_its_screen_closed)
{
    coop::FriendContainer box;
    std::vector<ContainerChange> changes;
    const std::vector<ItemCount> body{{0x8ED03, 400}, {0x15169, 2}};
    CHECK(box.View(0x1062A9, false));
    box.Look(body, changes);
    CHECK(!box.View(0x1062A9, true));
    box.Look(body, changes);
    CHECK(changes.empty());
    box.Closing({}, changes);
    CHECK(changes.size() == 2);
    int64_t taken = 0;
    for (const ContainerChange& c : changes)
        taken += c.change.count;
    CHECK(taken == -402 && changes[0].seq == 1 && changes[1].seq == 2);
    changes.clear();
    box.Closing({}, changes);
    box.View(0x1062A9, false);
    box.Look({{0x15169, 1}}, changes);
    CHECK(changes.empty());
    coop::FriendContainer aimed;
    aimed.View(0x1062A9, false);
    aimed.Look(body, changes);
    aimed.Closing({}, changes);
    CHECK(changes.empty());
}

TEST(moves_with_player_counts_only_what_went_between_them)
{
    const std::vector<ItemCount> boxBefore{{0x15169, 3}, {0x29F, 10}, {0xF, 50}, {0x4240, 1, 70}};
    const std::vector<ItemCount> boxNow{{0x29F, 8}, {0x4240, 1, 70}, {0x1234, 1}};
    std::vector<ItemCount> player{{0x15169, 3}, {0x29F, 7}, {0x1234, -1}, {0x4240, 1, 30}};
    auto moves = coop::MovesWithPlayer(boxBefore, boxNow, player);
    std::sort(moves.begin(), moves.end(), [](const ItemCount& a, const ItemCount& b) { return a.item < b.item; });
    CHECK((moves == std::vector<ItemCount>{{0x29F, -2}, {0x1234, 1}, {0x15169, -3}}));
    std::vector<ItemCount> left;
    for (const ItemCount& p : player)
        if (p.count)
            left.push_back(p);
    CHECK((left == std::vector<ItemCount>{{0x29F, 5}, {0x4240, 1, 30}}));
    std::vector<ItemCount> none;
    CHECK(coop::MovesWithPlayer(boxBefore, boxBefore, none).empty());
    CHECK(coop::MovesWithPlayer(boxBefore, {}, none).empty());
    std::vector<ItemCount> quest{{0x15169, 3}};
    CHECK(coop::MovesWithPlayer(boxBefore, boxBefore, quest).empty());
}

TEST(leftover_copies_without_a_host_to_ask_go_only_as_a_heap)
{
    CHECK(!coop::TakeLeftovers(0, true, true));
    CHECK(coop::TakeLeftovers(1, true, false));
    CHECK(!coop::TakeLeftovers(4, false, false));
    CHECK(coop::TakeLeftovers(5, false, false));
    CHECK(coop::TakeLeftovers(1, false, true));
}

TEST(leftover_copies_are_only_those_known_to_be_lost)
{
    coop::LeftoverFacts scorpion;
    scorpion.ref = 0xFF00179A;
    scorpion.base = 0x000EB401;
    scorpion.space = 0x000DA726;
    scorpion.x = -19400;
    scorpion.y = 4900;
    scorpion.alive = scorpion.enabled = true;
    CHECK(coop::IsLeftoverCopy(scorpion));
    auto but = [&](auto change) { coop::LeftoverFacts f = scorpion; change(f); return coop::IsLeftoverCopy(f); };
    CHECK(!but([](auto& f) { f.ref = 0x000F0A7E; }));      // the game's own
    CHECK(!but([](auto& f) { f.base = 0x000EB402; }));     // another kind
    CHECK(!but([](auto& f) { f.x = -10000; }));            // elsewhere
    CHECK(!but([](auto& f) { f.y = -2600; }));
    CHECK(!but([](auto& f) { f.space = 0x000D7505; }));
    CHECK(!but([](auto& f) { f.alive = false; }));         // a body, perhaps with things on it
    CHECK(!but([](auto& f) { f.enabled = false; }));       // already off: a second load finds nothing
    CHECK(!but([](auto& f) { f.known = true; }));
    CHECK(!but([](auto& f) { f.follows = true; }));
}

TEST(container_guard_lists_ours_first_without_zeros_or_repeats)
{
    std::vector<uint32_t> got = coop::ContainersInUse(0x0017B5B0, {0, 0x000D72AE, 0x0017B5B0, 0x000D72AE}, 8);
    CHECK(got.size() == 2 && got[0] == 0x0017B5B0 && got[1] == 0x000D72AE);
    CHECK(coop::ContainersInUse(0, {}, 8).empty());
    std::vector<uint32_t> many;
    for (uint32_t i = 1; i <= 20; ++i)
        many.push_back(i);
    got = coop::ContainersInUse(0x99, many, coop::ContainerGuard::kMax);
    CHECK(got.size() == coop::ContainerGuard::kMax && got[0] == 0x99 && got[1] == 1);
}

TEST(container_guard_holds_only_what_was_set_last)
{
    coop::ContainerGuard guard;
    CHECK(!guard.Holds(0x0017B5B0) && !guard.Holds(0));
    guard.Set({0x0017B5B0, 0x000D72AE});
    CHECK(guard.Holds(0x0017B5B0) && guard.Holds(0x000D72AE) && !guard.Holds(0x00123456) && !guard.Holds(0));
    guard.Set({0x000D72AE});
    CHECK(!guard.Holds(0x0017B5B0) && guard.Holds(0x000D72AE));
    guard.Set({});
    CHECK(!guard.Holds(0x000D72AE));
    std::atomic<bool> stop{false}, odd{false};
    std::thread reader([&] {
        while (!stop)
            if (guard.Holds(0x0017B5B1))
                odd = true;
    });
    for (int i = 0; i < 20000; ++i)
        guard.Set(i % 2 ? std::vector<uint32_t>{0x0017B5B0} : std::vector<uint32_t>{0x000D72AE, 0x0017B5B0});
    stop = true;
    reader.join();
    CHECK(!odd);
}

TEST(friend_container_watch_counts_quick_loot_takes_from_boxes_near_us)
{
    coop::FriendContainer c;
    std::vector<ContainerChange> changes;
    const uint32_t a = 0x1062A9, b = 0x1062AA;
    const std::vector<ItemCount> me{{0x29F, 5}};
    c.Watch({{a, {{0x15169, 3}}}, {b, {{0xF, 20}}}}, me, changes);
    CHECK(changes.empty());
    const std::vector<ItemCount> me2{{0x29F, 5}, {0x15169, 2}, {0xF, 20}};
    c.Watch({{a, {{0x15169, 1}}}, {b, {}}}, me2, changes);
    CHECK((changes.size() == 2 && changes[0].ref == a && changes[0].seq == 1 &&
        changes[0].change == ItemCount{0x15169, -2} && changes[1].ref == b && changes[1].seq == 2 &&
        changes[1].change == ItemCount{0xF, -20}));
    changes.clear();
    c.Watch({{a, {{0x15169, 1}}}, {b, {{0x15169, 4}}}}, me2, changes);
    CHECK(changes.empty());
    const std::vector<ItemCount> me3{{0x29F, 5}, {0x15169, 3}, {0xF, 20}};
    c.Watch({{a, {}}, {b, {{0x15169, 3}}}}, me3, changes);
    CHECK((changes.size() == 1 && changes[0].ref == a && changes[0].change == ItemCount{0x15169, -1}));
    changes.clear();
    c.SettleWatched(b, {});
    c.Watch({{a, {}}, {b, {}}}, me3, changes);
    CHECK(changes.empty());
    c.Watch({{a, {{0xF, 5}}}, {b, {}}}, {{0x29F, 5}, {0x15169, 3}, {0xF, 15}}, changes);
    CHECK((changes.size() == 1 && changes[0].seq == 4 && changes[0].change == ItemCount{0xF, 5}));
    changes.clear();
    c.Watch({{b, {}}}, {{0x29F, 5}, {0x15169, 3}, {0xF, 15}}, changes);
    c.Watch({{a, {}}, {b, {}}}, {{0x29F, 5}, {0x15169, 3}, {0xF, 20}}, changes);
    CHECK(changes.empty());
}

TEST(friend_container_watch_and_the_loot_screen_share_one_count)
{
    coop::FriendContainer c;
    std::vector<ContainerChange> changes;
    const uint32_t box = 0x1062A9;
    c.View(box, true);
    c.Look({{0x15169, 3}}, changes);
    c.Look({{0x15169, 2}}, changes);
    c.Closing({{0x15169, 2}}, changes);
    c.View(box, false);
    c.Watch({{box, {{0x15169, 2}}}}, {{0x15169, 1}}, changes);
    c.Watch({{box, {}}}, {{0x15169, 3}}, changes);
    CHECK((changes.size() == 2 && changes[1].seq == 2 && changes[1].change == ItemCount{0x15169, -2}));
    c.Heard({box, 1, {{0x15169, 2}}});
    CHECK(c.Look({}, changes).empty());
    c.Heard({box, 2, {}});
    CHECK(c.Look({}, changes).empty() && changes.size() == 2);
}

TEST(a_quick_loot_take_from_a_shared_box_reaches_the_host_and_isnt_put_back)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; })));
    auto waiting = [&] { std::vector<uint32_t> refs; buddy.BodiesWaiting(refs); return refs; };
    const uint32_t box = 0x1062A9;
    const std::vector<ItemCount> hostHas{{0x15169, 3}};
    host.SetNpcs(0x777, {});
    host.SetBodyContents(box, hostHas);
    host.SetSharedBoxes({box});
    CHECK((RunUntil({&host, &buddy}, [&] { return waiting() == std::vector<uint32_t>{box}; })));
    std::vector<ItemCount> fixes;
    CHECK((buddy.BodyFixes(box, {}, fixes) && fixes == hostHas));
    buddy.BodyDone(box);

    buddy.WatchContainers({{box, hostHas}}, {{0x29F, 5}});
    buddy.WatchContainers({{box, {}}}, {{0x29F, 5}, {0x15169, 3}});
    uint32_t next = 0;
    CHECK(buddy.NextBodyToCheck(next) && next == box && !buddy.BodyFixes(box, {}, fixes));
    std::vector<coop::Coop::ItemChangeFrom> asked;
    CHECK((RunUntil({&host, &buddy}, [&] {
        for (auto& c : host.TakeContainerChanges())
            asked.push_back(c);
        return !asked.empty();
    })));
    CHECK((asked.size() == 1 && asked[0].change.ref == box && asked[0].change.change == ItemCount{0x15169, -3}));
    host.ContainerChangeDone(asked[0].playerId, box, asked[0].change.seq, {0x15169, -2});
    host.SetBodyContents(box, {});
    std::vector<ItemCount> refunds;
    CHECK((RunUntil({&host, &buddy}, [&] { refunds = buddy.TakeItemRefunds(); return !refunds.empty(); })));
    CHECK((refunds.size() == 1 && refunds[0] == ItemCount{0x15169, -2}));
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.BodyFixes(box, {}, fixes); })));
    CHECK(fixes.empty());
    buddy.Stop();
    host.Stop();
}

TEST(friend_container_open_on_screen_is_matched_only_once_closed)
{
    coop::FriendContainer box;
    std::vector<ContainerChange> changes;
    const std::vector<ItemCount> ours{{0x103B1B, 5}};
    const std::vector<ItemCount> wanted{{0x103B1B, -5}, {0x15169, 3}};
    auto same = [](std::vector<ItemCount> a, std::vector<ItemCount> b) {
        auto byItem = [](const ItemCount& x, const ItemCount& y) { return x.item < y.item; };
        std::sort(a.begin(), a.end(), byItem);
        std::sort(b.begin(), b.end(), byItem);
        return a == b;
    };
    box.View(0x1062A9, true);
    box.Look(ours, changes, false);
    box.Heard({0x1062A9, 0, {{0x15169, 3}}});
    CHECK(same(box.Look(ours, changes, false), wanted));
    CHECK(same(box.Look(ours, changes, false), wanted));
    CHECK(changes.empty());
    box.Closing(ours, changes);
    box.View(0x1062A9, false);
    CHECK(same(box.Look(ours, changes), wanted));
    CHECK(box.Look(ours, changes).empty() && changes.empty());

    coop::FriendContainer late;
    late.View(0x1062A9, true);
    late.Look(ours, changes, false);
    late.Heard({0x1062A9, 0, {{0x15169, 3}}});
    CHECK(!late.Look(ours, changes, false).empty());
    const std::vector<ItemCount> took{{0x103B1B, 2}};
    late.Closing(took, changes);
    CHECK((changes.size() == 1 && changes[0].seq == 1 && changes[0].change == ItemCount{0x103B1B, -3}));
    changes.clear();
    late.View(0x1062A9, false);
    CHECK(late.Look(took, changes).empty());
    late.Heard({0x1062A9, 1, {{0x15169, 3}}});
    CHECK(same(late.Look(took, changes), {{0x103B1B, -2}, {0x15169, 3}}));
    coop::FriendContainer equal;
    equal.View(0x1062A9, true);
    equal.Look(ours, changes, false);
    equal.Heard({0x1062A9, 0, ours});
    CHECK(equal.Look(ours, changes, false).empty());
    equal.Heard({0x1062A9, 0, {{0x15169, 3}}});
    CHECK(!equal.Look(ours, changes, false).empty());
}

TEST(groups_that_turn_on_a_friend_too)
{
    CHECK(coop::GroupTurns(0x000DA12A) && coop::GroupTurns(0x0011D217) && coop::GroupTurns(0x0011C54C));
    CHECK(!coop::GroupTurns(0));
    CHECK(coop::GroupTurns(0x0015F5B9) && coop::GroupTurns(0x0012424B) && coop::GroupTurns(0x00105D4D));
    CHECK(!coop::GroupTurns(0x001543B8));   // Lucius only moves the quest
}

TEST(inventory_gate_keeps_changes_until_the_loot_screen_closes)
{
    coop::InventoryGate gate;
    std::string made;
    auto note = [&](char c) { return [&made, c] { made += c; }; };
    const uint32_t body = 0xFF001340, player = 0x14, other = 0x1062A9, merchant = 0x104C80, chest = 0x104C81;

    gate.Frame(false, {body, 0, player});
    CHECK(!gate.ScreenOpen() && !gate.Busy(body) && !gate.Busy(player) && !gate.Busy(0));
    CHECK(gate.Do(player, note('a')) && made == "a");

    gate.Frame(true, {body, 0, player});
    CHECK(gate.ScreenOpen() && gate.Busy(body) && gate.Busy(player) && !gate.Busy(other) && !gate.Busy(0));
    CHECK(!gate.Do(player, note('b')));
    CHECK(!gate.Do(body, note('c')));
    CHECK(gate.Do(other, note('d')));
    CHECK(gate.Flush() == 0 && made == "ad" && gate.Waiting() == 2);

    gate.Frame(false, {});
    CHECK(!gate.Do(player, note('e')) && made == "ad");
    CHECK(gate.Flush() == 3 && made == "adbce" && gate.Waiting() == 0);
    CHECK(gate.Do(player, note('f')) && made == "adbcef");

    gate.Frame(true, {body, 0, player});
    gate.Do(body, note('g'));
    gate.Do(player, note('h'));
    gate.Frame(true, {other, 0, player});
    CHECK(gate.Flush() == 1 && made == "adbcefg" && gate.Waiting() == 1);
    gate.Frame(false, {});
    CHECK(gate.Flush() == 1 && made == "adbcefgh");

    gate.Frame(true, {chest, merchant, player});
    CHECK(gate.Busy(chest) && gate.Busy(merchant) && gate.Busy(player) && !gate.Busy(body));
    gate.Frame(true, {0, 0, player});
    CHECK(gate.ScreenOpen() && gate.Busy(player) && !gate.Busy(0));

    auto [kept, dropped] = gate.TakeCounts();
    CHECK(kept == 5 && dropped == 0);
    for (size_t i = 0; i <= coop::InventoryGate::kTooManyKept; ++i)
    {
        CHECK(!gate.TooMany());
        gate.Do(player, note('x'));
    }
    CHECK(gate.TooMany());
    for (size_t i = gate.Waiting(); i < coop::InventoryGate::kMaxKept + 3; ++i)
        gate.Do(player, note('x'));
    CHECK(gate.Waiting() == coop::InventoryGate::kMaxKept && gate.TakeCounts().second == 3);
    gate.Clear();
    gate.Frame(false, {});
    CHECK(gate.Flush() == 0 && gate.Waiting() == 0 && made == "adbcefgh");
}

TEST(host_bodies_lists_go_to_each_friend_when_they_are_news)
{
    coop::HostBodies bodies;
    const uint32_t a = 0x1062A9, b = 0xFF001340;
    const std::vector<ItemCount> first{{0x15169, 3}}, second{{0x15169, 1}, {0x103B1B, 5}};
    uint32_t ref = 0;
    CHECK(bodies.Next(1, ref) == nullptr);
    CHECK(bodies.Set(a, first) && !bodies.Set(a, first) && bodies.Has(a) && !bodies.Has(b));
    const std::vector<ItemCount>* list = bodies.Next(1, ref);
    CHECK((list && ref == a && *list == first));
    CHECK(bodies.Next(1, ref) == nullptr && bodies.Next(1, ref) == nullptr);
    list = bodies.Next(2, ref);
    CHECK((list && ref == a && *list == first && bodies.Next(2, ref) == nullptr));
    CHECK(bodies.Set(a, second) && bodies.Set(b, {}));
    std::map<uint32_t, std::vector<ItemCount>> got;
    while ((list = bodies.Next(1, ref)) != nullptr)
        got[ref] = *list;
    CHECK((got.size() == 2 && got[a] == second && got[b].empty()));
    while (bodies.Next(2, ref))
        ;
    bodies.Touch(1, a);
    list = bodies.Next(1, ref);
    CHECK((list && ref == a && *list == second && bodies.Next(1, ref) == nullptr && bodies.Next(2, ref) == nullptr));
    bodies.Touch(1, 0x555);
    CHECK(bodies.Next(1, ref) == nullptr);
    bodies.KeepOnly([&](uint32_t r) { return r == b; });
    CHECK(!bodies.Has(a) && bodies.Has(b) && bodies.Count() == 1 && bodies.Next(1, ref) == nullptr);
    CHECK(bodies.Set(a, second));
    list = bodies.Next(1, ref);
    CHECK((list && ref == a && bodies.Next(1, ref) == nullptr));
    bodies.Left(2);
    got.clear();
    while ((list = bodies.Next(2, ref)) != nullptr)
        got[ref] = *list;
    CHECK(got.size() == 2);
    for (uint32_t i = 0; i < coop::kMaxBodies + 10; ++i)
        bodies.Set(0x5000 + i, first);
    CHECK(bodies.Count() == coop::kMaxBodies && !bodies.Set(0x9999, first) && bodies.Set(a, first));
}

TEST(friend_bodies_keep_the_hosts_list_until_our_copy_can_take_it)
{
    coop::FriendBodies bodies;
    const uint32_t a = 0x1062A9, b = 0xFF001340;
    auto waiting = [&] { std::vector<uint32_t> refs; bodies.Waiting(refs); return refs; };
    std::vector<ItemCount> fixes;
    const std::vector<ItemCount> ours{{0x103B1B, 5}};
    CHECK(waiting().empty() && !bodies.Fixes(a, ours, fixes));
    bodies.Heard({a, 0, {{0x15169, 9}}});
    bodies.Heard({a, 0, {{0x15169, 3}}});
    bodies.Heard({b, 0, {}});
    bodies.Heard({0, 0, {}});
    CHECK((waiting() == std::vector<uint32_t>{a, b}));
    CHECK(bodies.Fixes(a, ours, fixes));
    std::sort(fixes.begin(), fixes.end(), [](const ItemCount& x, const ItemCount& y) { return x.item < y.item; });
    CHECK((fixes == std::vector<ItemCount>{{0x15169, 3}, {0x103B1B, -5}}));
    bodies.Done(a);
    CHECK((waiting() == std::vector<uint32_t>{b}));
    CHECK(bodies.Fixes(b, ours, fixes) && fixes.size() == 1 && fixes[0].count == -5);
    bodies.Done(b);
    bodies.Done(0x555);

    uint32_t next = 0;
    CHECK(bodies.NextToCheck(next) && next == a);
    CHECK((bodies.Fixes(a, {{0x15169, 3}}, fixes) && fixes.empty()));
    CHECK((bodies.Fixes(a, {{0x15169, 3}, {0x103B1B, 2}}, fixes) && fixes == std::vector<ItemCount>{{0x103B1B, -2}}));
    CHECK(bodies.NextToCheck(next) && next == b);
    CHECK(bodies.NextToCheck(next) && next == a);
    bodies.Heard({b, 0, {{0x15169, 1}}});
    CHECK(bodies.NextToCheck(next) && next == a && bodies.NextToCheck(next) && next == a);
    bodies.Done(b);
    bodies.Forget(a);
    CHECK(!bodies.Fixes(a, ours, fixes) && bodies.NextToCheck(next) && next == b);
    bodies.Forget(b);
    CHECK(!bodies.NextToCheck(next) && bodies.Count() == 0);
    bodies.Heard({a, 0, {{0x15169, 3}}});
    bodies.Heard({b, 0, {}});
    bodies.Done(a);
    bodies.Done(b);

    bodies.OurChange(a, 4);
    bodies.OurChange(b, 5);
    bodies.Heard({a, 3, {{0x15169, 3}}});
    CHECK((waiting() == std::vector<uint32_t>{a} && !bodies.Fixes(a, {}, fixes)));
    bodies.Heard({a, 4, {{0x15169, 1}}});
    CHECK((bodies.Fixes(a, {}, fixes) && fixes == std::vector<ItemCount>{{0x15169, 1}}));
    bodies.Heard({a, 7, {}});
    CHECK(bodies.Fixes(a, {}, fixes) && fixes.empty());

    for (uint32_t i = 0; i < coop::kMaxBodies + 5; ++i)
        bodies.Heard({0x5000 + i, 0, {}});
    CHECK(bodies.Count() == coop::kMaxBodies && !bodies.Fixes(a, {}, fixes) && !bodies.Fixes(0x5000, {}, fixes) &&
        bodies.Fixes(0x5000 + coop::kMaxBodies, {}, fixes));
    bodies.Reset();
    CHECK(waiting().empty() && bodies.Count() == 0);
    bodies.Heard({a, 0, {}});
    CHECK(bodies.Fixes(a, {}, fixes));
}

TEST(a_bodys_contents_reach_the_friend_as_it_dies_and_again_after_their_take)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; })));
    auto waiting = [&] { std::vector<uint32_t> refs; buddy.BodiesWaiting(refs); return refs; };
    const uint32_t body = 0x159615, alive = 0x159616;
    std::vector<NpcState> npcs{{body, 1, 2, 3, 0, net::kNpcDead, 0, 0, 65}, {alive, 4, 5, 6, 0, 0, 0, 65, 65}};
    host.SetNpcs(0x777, npcs);
    const std::vector<ItemCount> hostHas{{0x15169, 3}};
    host.SetBodyContents(body, hostHas);
    host.SetBodyContents(alive, hostHas);
    host.SetBodyContents(0x159617, {{0x15169, 1}, {0xFF000123, 1}});
    CHECK((RunUntil({&host, &buddy}, [&] { return !waiting().empty(); })));
    RunUntil({&host, &buddy}, [] { return false; }, 200);
    CHECK((waiting() == std::vector<uint32_t>{body}));
    std::vector<ItemCount> fixes;
    CHECK((buddy.BodyFixes(body, {{0x15169, 1}}, fixes) && fixes == std::vector<ItemCount>{{0x15169, 2}}));
    buddy.BodyDone(body);
    CHECK(waiting().empty());

    buddy.ViewContainer(body);
    buddy.LookAtContainer(hostHas);
    CHECK((RunUntil({&host, &buddy}, [&] { return host.ViewedContainers() == std::vector<uint32_t>{body}; })));
    buddy.LookAtContainer({});
    host.SetContainerContents(body, {{0x15169, 3}, {0x103B1B, 1}});
    std::vector<coop::Coop::ItemChangeFrom> asked;
    CHECK((RunUntil({&host, &buddy}, [&] {
        for (auto& c : host.TakeContainerChanges())
            asked.push_back(c);
        return !asked.empty() && !waiting().empty();
    })));
    CHECK((asked.size() == 1 && asked[0].change.ref == body && asked[0].change.change == ItemCount{0x15169, -3}));
    RunUntil({&host, &buddy}, [] { return false; }, 200);
    CHECK(!buddy.BodyFixes(body, {}, fixes));
    host.SetBodyContents(body, {{0x103B1B, 1}});
    host.ContainerChangeDone(asked[0].playerId, asked[0].change.ref, asked[0].change.seq, {});
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.BodyFixes(body, {}, fixes); })));
    CHECK((fixes == std::vector<ItemCount>{{0x103B1B, 1}}));

    buddy.BodyDone(body);
    npcs[0].flags = 0;
    host.SetNpcs(0x777, npcs);
    RunUntil({&host, &buddy}, [] { return false; }, 200);
    host.SetBodyContents(body, {{0x103B1B, 1}});
    npcs[0].flags = net::kNpcDead;
    host.SetNpcs(0x777, npcs);
    CHECK((RunUntil({&host, &buddy}, [&] { return waiting() == std::vector<uint32_t>{body}; })));
    buddy.BodyDone(body);

    const uint32_t box = 0x1062A9, away = 0x1062AA;
    host.SetBodyContents(box, {{0x15169, 2}});
    host.SetBodyContents(away, {{0x15169, 9}});
    host.SetSharedBoxes({box});
    CHECK((RunUntil({&host, &buddy}, [&] { return waiting() == std::vector<uint32_t>{box}; })));
    RunUntil({&host, &buddy}, [] { return false; }, 200);
    CHECK((waiting() == std::vector<uint32_t>{box}));
    CHECK((buddy.BodyFixes(box, {}, fixes) && fixes == std::vector<ItemCount>{{0x15169, 2}}));
    buddy.BodyDone(box);
    host.SetContainerContents(box, {{0x15169, 1}});
    CHECK((RunUntil({&host, &buddy}, [&] { return waiting() == std::vector<uint32_t>{box}; })));
    CHECK((buddy.BodyFixes(box, {{0x15169, 2}}, fixes) && fixes == std::vector<ItemCount>{{0x15169, -1}}));
    buddy.BodyDone(box);
    host.SetSharedBoxes({});
    RunUntil({&host, &buddy}, [] { return false; }, 200);
    uint32_t next = 0;
    CHECK(buddy.NextBodyToCheck(next) && buddy.BodyFixes(box, {{0x15169, 1}}, fixes) && fixes.empty());
    host.SetBodyContents(box, {{0x15169, 1}});
    host.SetSharedBoxes({box});
    CHECK((RunUntil({&host, &buddy}, [&] { return waiting() == std::vector<uint32_t>{box}; })));
    buddy.Stop();
    host.Stop();
}

TEST(fake_lag_setting_is_read_or_left_off)
{
    net::FakeLag lag;
    CHECK(net::ParseFakeLag("200,0,5", lag) && lag.pingMs == 200 && lag.jitterMs == 0 && lag.lossPercent == 5);
    CHECK(net::ParseFakeLag("100", lag) && lag.pingMs == 100 && !lag.jitterMs && !lag.lossPercent);
    for (const char* bad : {"", "abc", "100,", "-5", "100,0,101", "99999", "1,2,3,4", "100 ms"})
        CHECK(!net::ParseFakeLag(bad, lag) && !lag.On());
    CHECK(!net::ParseFakeLag(nullptr, lag) && !lag.On());
}

TEST(a_place_that_takes_gear_takes_it_from_one_player)
{
    using S = coop::SceneOf;
    CHECK(coop::SceneOfScript(0x000FB4DD) == S::OwnGame && coop::SceneOfScript(0x000FB4DE) == S::OwnGame);
    CHECK(coop::SceneOfScript(coop::SceneStartedBy(0x000A46CC)) == S::SpeakerHere);
    CHECK(coop::SceneOfScript(coop::SceneStartedBy(0x0017A972)) == S::Speaker);
    CHECK(coop::SceneOfScript(0) == S::Everyone && coop::SceneOfScript(coop::SceneStartedBy(0x00129D1E)) == S::Everyone);
    for (const coop::GearLockerId& l : coop::kGearLockers)
        if (l.id == 0x0E3669 || l.id == 0x136A26)   // Hidden Valley's chest and the arena's: only the speaker's gear
            CHECK(!l.line);
        else
            CHECK(l.line);
}

TEST(gear_lockers_catch_a_joiner_up_without_taking_or_giving_twice)
{
    coop::GearLockers lockers;
    const uint32_t tops = 0x00127D84, gomorrah = 0x0012795C, arena = 0x00136A26, other = 0x00123456;
    lockers.Add(tops, true);
    lockers.Add(gomorrah, true);
    lockers.Add(arena, false);
    CHECK(lockers.Is(tops) && lockers.TakenInLine(gomorrah) && !lockers.TakenInLine(arena) && !lockers.Is(other));
    CHECK(!lockers.Is(0));
    lockers.Add(0, true);
    CHECK(lockers.All().size() == 3);

    net::PlayerCommand take{net::PlayerCommandKind::RemoveAllTypedItems, coop::kHoldoutWeapons, tops, {1, 0, 40},
        static_cast<uint8_t>(5 << net::kCommandArgsShift)};
    lockers.Taken(take);
    lockers.Taken(take);
    net::PlayerCommand notLocker = take;
    notLocker.ref = other;
    lockers.Taken(notLocker);
    net::PlayerCommand give{net::PlayerCommandKind::GiveAllItems, 0, other};
    lockers.Taken(give);
    CHECK(lockers.Active(tops) && !lockers.Active(other) && !lockers.Active(gomorrah));
    auto holds = [&](uint32_t ref) { return ref == tops; };
    std::vector<net::PlayerCommand> joiner = lockers.ForJoiner(holds);
    CHECK(joiner.size() == 3);
    int takes = 0, gives = 0;
    for (const net::PlayerCommand& c : joiner)
    {
        if (c.ref == tops)
        {
            ++takes;
            CHECK(c.kind == net::PlayerCommandKind::RemoveAllTypedItems && (c.flags & net::kCommandOnlyIfEmpty) &&
                c.form == coop::kHoldoutWeapons && c.n[2] == 40 &&
                ((c.flags & net::kCommandArgsMask) >> net::kCommandArgsShift) == 5);
        }
        else
        {
            ++gives;
            CHECK(c.kind == net::PlayerCommandKind::GiveAllItems && !(c.flags & net::kCommandOnlyIfEmpty) &&
                ((c.flags & net::kCommandArgsMask) >> net::kCommandArgsShift) == 1);
        }
    }
    CHECK(takes == 1 && gives == 2);
    joiner = lockers.ForJoiner([](uint32_t) { return false; });
    CHECK(joiner.size() == 3);
    for (const net::PlayerCommand& c : joiner)
        CHECK(c.kind == net::PlayerCommandKind::GiveAllItems);
    lockers.GivenBack(tops);
    CHECK(!lockers.Active(tops));
    joiner = lockers.ForJoiner(holds);
    CHECK(joiner.size() == 2);
    for (const net::PlayerCommand& c : joiner)
        CHECK(c.ref != tops);

    for (int type = 40; type < 50; ++type)
        lockers.Taken({net::PlayerCommandKind::RemoveAllTypedItems, 0, arena, {1, 0, type}});
    CHECK(lockers.ForJoiner([](uint32_t) { return true; }).size() == coop::GearLockers::kMaxTakesPerLocker);
    for (uint32_t i = 1; i < 200; ++i)
        lockers.Add(0x00200000 + i, false);
    CHECK(lockers.All().size() == coop::GearLockers::kMaxLockers);
    lockers.Clear();
    CHECK(lockers.All().empty() && !lockers.Active(arena));
}

TEST(each_player_gets_their_own_honest_hearts_reward_box)
{
    coop::GearLockers lockers;
    const uint32_t box = 0x02011602, tops = 0x00127D84;
    lockers.AddReward(box);
    lockers.Add(box, true);
    lockers.Add(tops, true);
    CHECK(lockers.IsPrivate(box) && lockers.IsReward(box) && !lockers.Is(box));
    CHECK(lockers.IsPrivate(tops) && !lockers.IsReward(tops));
    for (const net::PlayerCommand& c : lockers.ForJoiner([](uint32_t) { return false; }))
        CHECK(c.ref != box);
    net::PlayerCommand intoBox{net::PlayerCommandKind::RemoveAllItems, 0, box};
    lockers.Taken(intoBox);
    CHECK(!lockers.Active(box));

    std::vector<coop::RewardItem> items(std::begin(coop::kHonestHeartsReward.items),
        std::end(coop::kHonestHeartsReward.items));
    CHECK(items.size() == 9 && coop::kHonestHeartsReward.stage == 10);
    CHECK(coop::RewardToAdd(items, [](uint32_t) { return 0; }).size() == 9);
    std::vector<coop::RewardItem> rest = coop::RewardToAdd(items, [](uint32_t id) {
        return id == 0x00A3E0 || id == 0x010729 ? 1 : 0;
    });
    CHECK(rest.size() == 7);
    for (const coop::RewardItem& i : rest)
        CHECK(i.id != 0x00A3E0 && i.id != 0x010729 && i.health > 0.7f && i.health < 0.9f);
    CHECK(coop::RewardToAdd(items, [](uint32_t) { return 1; }).empty());
}

TEST(a_gear_give_back_in_another_players_replayed_use_is_ours_after_the_replay)
{
    coop::GearLockers lockers;
    const uint32_t tops = 0x00127D84, companionLocker = 0x00128595;
    lockers.Add(tops, true);
    using K = net::PlayerCommandKind;
    using R = coop::GearLockers::InReplay;
    net::PlayerCommand giveBack{K::GiveAllItems, 0, tops};
    net::PlayerCommand giveTyped{K::GiveAllTypedItems, 0, tops};
    net::PlayerCommand take{K::RemoveAllTypedItems, 0, tops};
    net::PlayerCommand takeAll{K::RemoveAllItems, 0, tops};
    net::PlayerCommand companion{K::GiveAllTypedItems, 0, companionLocker};
    net::PlayerCommand item{K::AddItem, 0x0007EA24, tops};
    CHECK(lockers.ForReplayedUse(giveBack) == R::OursAfter);
    CHECK(lockers.ForReplayedUse(giveTyped) == R::OursAfter);
    CHECK(lockers.ForReplayedUse(take) == R::NotDone);
    CHECK(lockers.ForReplayedUse(takeAll) == R::NotDone);
    CHECK(lockers.ForReplayedUse(companion) == R::NotDone);
    CHECK(lockers.ForReplayedUse(item) == R::NotDone);
    net::PlayerCommand none{K::GiveAllItems, 0, 0};
    CHECK(lockers.ForReplayedUse(none) == R::NotDone);
}

TEST(each_player_is_searched_on_their_own)
{
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> game;   // the host's game's variables
    auto read = [&](const coop::SearchVar& v) { return game[{v.form, v.var}]; };
    auto write = [&](const coop::SearchVar& v, uint64_t bits) { game[{v.form, v.var}] = bits; };
    const int rush = coop::SearchPlaceOfGuard(0x1185D4);
    CHECK(rush >= 0 && coop::SearchPlaceOfLocker(0x1715B3) == rush && coop::SearchPlaceOfScript(0x1715B1) == rush);
    CHECK(coop::SearchPlaceOfGuard(0) < 0 && coop::SearchPlaceOfScript(0) < 0 && coop::SearchPlaceOfLocker(0) < 0);
    CHECK(coop::SearchPlaceOfLocker(0x139B6B) < 0);   // the Fort stays shared
    CHECK(coop::IsSearchVar(0x1185D4, 4) && !coop::IsSearchVar(0x1185D4, 1) && !coop::IsSearchVar(0, 0));
    uint64_t& searched = game[{0x1185D4, 4}];
    coop::Searches s;
    s.Joined(1, 0, read, write);
    CHECK(s.Changes(read).size() > 1);   // a friend who comes in is told they haven't been searched anywhere
    CHECK(s.Changes(read).empty());

    // the friend is searched; the host, who wasn't, still is stopped at the door
    s.Turn(rush, 1, 1000, read, write);
    CHECK(s.Whose(rush) == 1 && searched == 0);
    searched = 7;
    s.GearMoved(rush, true, 1000, read);
    auto told = s.Changes(read);
    CHECK(told.size() == 1 && told[0].first == 1 && told[0].second == (net::ScriptVar{0x1185D4, 4, 7}));
    s.Update(1000 + coop::Searches::kAfterGearMs - 1, read, write);
    CHECK(s.Whose(rush) == 1);
    s.Update(1000 + coop::Searches::kAfterGearMs, read, write);
    CHECK(s.Whose(rush) == 0 && searched == 0);

    // the host is searched too; each leaves with only their own search undone, in either order
    s.Turn(rush, 0, 9000, read, write);
    searched = 7;
    s.Turn(rush, 1, 10000, read, write);
    CHECK(searched == 7);
    searched = 0;
    s.Turn(rush, 0, 11000, read, write);
    CHECK(searched == 7);
    told = s.Changes(read);
    CHECK(told.size() == 1 && told[0].second.bits == 0);

    // a friend who leaves mid-search and comes back starts unsearched, and the host's own value is back
    s.Turn(rush, 1, 12000, read, write);
    searched = 5;
    s.Joined(1, 13000, read, write);
    CHECK(s.Whose(rush) == 0 && searched == 7);
    s.Turn(rush, 1, 14000, read, write);
    CHECK(searched == 0);
    s.AllToHost(15000, read, write);
    CHECK(searched == 7);
    CHECK(s.ToSave().empty());
    s.Turn(rush, 1, 16000, read, write);
    searched = 0;

    // saved in the friend's turn: the host's own value goes with the save and is back after loading it
    auto saved = s.ToSave();
    CHECK(saved.size() == 1 && saved[0].guard == 0x1185D4 && saved[0].bits[0] == 7);
    s.Loaded();
    CHECK(s.Whose(rush) == 0 && searched == 0);
    CHECK(coop::Searches::Restore(saved[0], write) && searched == 7);
    saved[0].bits[3] = 0xFFFFFFFFFFFFFFFF;
    coop::Searches::Saved values;
    coop::SaveNote note{"Save 12 - Primm", 0x1DC0FFEE12345678, coop::ToText(saved[0])}, back;
    CHECK(coop::FromLine(coop::ToLine(note), back) && back.save == note.save && back.written == note.written);
    CHECK(coop::FromText(back.text, values) && values.guard == 0x1185D4 && values.bits[0] == 7);
    CHECK(values.bits[3] == 0xFFFFFFFFFFFFFFFF);
    // the game puts the file in place just after the save is announced; one made earlier or much later isn't it
    const uint64_t second = 10000000, made = note.written;
    CHECK(note.IsOf(made) && note.IsOf(made + 3 * second) && note.IsOf(made - second));
    CHECK(!note.IsOf(0) && !note.IsOf(made - 60 * second) && !note.IsOf(made + 3600 * second));
    CHECK(!coop::FromLine("", back) && !coop::FromLine("12\tSave", back) && !coop::FromLine("12\t..\\x\tsaid 1 2", back));
    CHECK(!coop::FromText("search 123 7 0 0 0", values) && !coop::FromText("said 1185D4 159A4B", values));
    saved[0].guard = 0x123;
    CHECK(!coop::Searches::Restore(saved[0], write));
}

TEST(a_replayed_line_is_never_ours_however_late_it_ends)
{
    const uint32_t guard = 0x1185D4, asks = 0x159A4C, stowed = 0x159A4B;
    coop::ReplayedLines r;
    r.Say({guard, asks}, 1000);
    CHECK(r.Has({guard, asks}, 1000) && !r.Has({0x14, asks}, 1000) && !r.Has({guard, stowed}, 1000));
    // the next one starts before the first has ended; the last ends when the guard talks to us, minutes later
    r.Say({guard, stowed}, 3000);
    CHECK(r.Has({guard, asks}, 3000) && r.Has({guard, stowed}, 200000));
    CHECK(!r.Has({guard, stowed}, 3000 + coop::ReplayedLines::kKeptMs));
    // a save has each one's last line on them, and it ends again in a game that never heard it
    r.Say({0x123, asks}, 4000);
    auto saved = r.ToSave(5000);
    CHECK(saved.size() == 2 && saved[1].speaker == guard && saved[1].line == stowed);
    coop::ReplayedLine line;
    coop::ReplayedLines later;
    CHECK(coop::FromText(coop::ToText(saved[1]), line));
    later.Say(line, 0xFFFFFFF0u);   // the tick count goes round
    CHECK(later.Has({guard, stowed}, 5) && !later.Has({guard, stowed}, 0xFFFFFFF0u + coop::ReplayedLines::kKeptMs));
    CHECK(!coop::FromText("search 1185D4 7 0 0 0", line) && !coop::FromText("said 0 0", line));
}

TEST(a_guard_stops_whoever_came_in)
{
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> game;
    auto read = [&](const coop::SearchVar& v) { return game[{v.form, v.var}]; };
    auto write = [&](const coop::SearchVar& v, uint64_t bits) { game[{v.form, v.var}] = bits; };
    const int tops = coop::SearchPlaceOfGuard(0x128594), luxe = coop::SearchPlaceOfGuard(0x163466);
    uint64_t& atTops = game[{0x128588, 1}];
    uint64_t& atLuxe = game[{0x10D2C6, 53}];
    const uint32_t after = coop::Searches::kAfterGearMs;
    uint8_t who = 9;
    coop::Searches s;
    CHECK(!s.Stops(tops, who, read) && who == 9);

    // both come in within seconds: the last one first, then the other, who still waits
    s.Turn(tops, 0, 1000, read, write, true);
    s.Turn(tops, 1, 2000, read, write, true);
    CHECK(s.Stops(tops, who, read) && who == 1);
    s.Turn(tops, 1, 5000, read, write);
    s.GearMoved(tops, true, 6000, read);
    atTops = 1;
    CHECK(!s.Stops(tops, who, read));
    s.Update(6000 + after, read, write);
    CHECK(s.Stops(tops, who, read) && who == 0 && atTops == 0);
    s.GearMoved(tops, true, 8000, read);
    atTops = 1;
    s.Update(8000 + after, read, write);
    CHECK(s.Whose(tops) == 0 && atTops == 1 && !s.Stops(tops, who, read));

    // the host leaves: this guard would go for the friend inside again if the host's own value were back
    s.Turn(tops, 0, 20000, read, write, true);
    s.GearMoved(tops, false, 20000, read);
    CHECK(!s.Stops(tops, who, read));
    s.Update(20000, read, write);
    CHECK(s.Whose(tops) == 0);   // their script is still at it
    atTops = 0;
    CHECK(!s.Stops(tops, who, read));
    s.Update(20001, read, write);
    CHECK(s.Whose(tops) == 1 && atTops == 1);
    CHECK(s.ToSave().size() == 1 && s.ToSave()[0].bits[0] == 0);
    s.Update(999999, read, write);
    CHECK(s.Whose(tops) == 1);
    s.Present({1}, 999999, read, write);
    CHECK(s.Whose(tops) == 1);
    s.Present({}, 999999, read, write);   // the friend left the game
    CHECK(s.Whose(tops) == 0 && atTops == 0);

    // elsewhere the host's own is back at once, and talking on after the search doesn't hold it up
    s.Turn(luxe, 1, 30000, read, write, true);
    s.GearMoved(luxe, true, 31000, read);
    atLuxe = 1;
    s.Turn(luxe, 1, 31500, read, write);
    s.Update(31500 + after, read, write);
    CHECK(s.Whose(luxe) == 0 && atLuxe == 0);
}

TEST(another_players_use_leaves_a_friends_own_search)
{
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> game;   // the friend's game's variables
    auto read = [&](const coop::SearchVar& v) { return game[{v.form, v.var}]; };
    auto write = [&](const coop::SearchVar& v, uint64_t bits) { game[{v.form, v.var}] = bits; };
    const int rush = coop::SearchPlaceOfGuard(0x1185D4);
    const uint32_t hold = coop::OwnSearch::kHoldMs;
    uint64_t& searched = game[{0x1185D4, 4}];
    coop::OwnSearch s;
    searched = 7;
    s.OthersUse(-1, 1000, read);
    s.OthersUse(rush, 1000, read);
    searched = 0;   // the host left: the script here clears it
    s.Update(1000, read, write);
    CHECK(searched == 7);
    searched = 0;   // a script of theirs that ends later
    s.Update(1000 + hold, read, write);
    CHECK(searched == 7);
    searched = 0;   // over: our own scripts are free again
    s.Update(1001 + hold, read, write);
    CHECK(searched == 0);

    // the host's game says something new about us meanwhile, and we leave ourselves
    searched = 7;
    s.OthersUse(rush, 9000, read);
    searched = 0;
    s.Told(0x1185D4, 4, 0);
    s.Update(9001, read, write);
    CHECK(searched == 0);
    searched = 7;
    s.OthersUse(rush, 20000, read);
    s.OwnUse(rush);
    searched = 0;
    s.Update(20001, read, write);
    CHECK(searched == 0);
}

TEST(holdout_weapons_kept_go_by_each_players_own_sneak)
{
    CHECK(coop::HoldoutListFor(coop::kHoldoutWeapons, 60) == coop::kImprovedHoldoutWeapons);
    CHECK(coop::HoldoutListFor(coop::kImprovedHoldoutWeapons, 49.9f) == coop::kHoldoutWeapons);
    CHECK(coop::HoldoutListFor(coop::kImprovedHoldoutWeapons, 50) == coop::kImprovedHoldoutWeapons);
    CHECK(coop::HoldoutListFor(0x00179347, 10) == 0x00179347);
    CHECK(coop::HoldoutListFor(0, 80) == 0);
}

TEST(a_light_that_cannot_be_carried_is_no_item)
{
    CHECK(coop::IsFixtureLight(0x1E, 0) && coop::IsFixtureLight(0x1E, 1 | 8));
    CHECK(!coop::IsFixtureLight(0x1E, 2) && !coop::IsFixtureLight(0x1E, 2 | 8));
    CHECK(!coop::IsFixtureLight(0x28, 0));
}

TEST(host_takes_the_nearest_of_an_item_when_the_friends_condition_isnt_there)
{
    const uint32_t gun = 0x15169, ammo = 0x103B1B;
    const std::vector<ItemCount> body{{ammo, 10}, {gun, 1, 40, 0}, {gun, 2, 80, 0}, {gun, 1, 62, 1}};
    using Kinds = std::vector<ItemCount>;

    auto exact = coop::PlanContainerTake(body, {gun, -1, 80, 0});
    CHECK(exact.taken == 1 && exact.missing == 0 && (exact.removes == Kinds{{gun, -1, 80, 0}}));

    auto partial = coop::PlanContainerTake(body, {ammo, -25});
    CHECK(partial.taken == 10 && partial.missing == 15 && (partial.removes == Kinds{{ammo, -10}}));

    // the nearest condition with the same mods, though the modded one is nearer still
    auto closest = coop::PlanContainerTake(body, {gun, -1, 61, 0});
    CHECK(closest.taken == 1 && closest.missing == 0 && (closest.removes == Kinds{{gun, -1, 80, 0}}));
    auto low = coop::PlanContainerTake(body, {gun, -1, 41, 0});
    CHECK((low.removes == Kinds{{gun, -1, 40, 0}}));

    auto spills = coop::PlanContainerTake(body, {gun, -5, 80, 0});
    CHECK(spills.taken == 4 && spills.missing == 1 &&
        (spills.removes == Kinds{{gun, -2, 80, 0}, {gun, -1, 40, 0}, {gun, -1, 62, 1}}));

    auto none = coop::PlanContainerTake(body, {0x999, -2});
    CHECK(none.taken == 0 && none.missing == 2 && none.removes.empty());
    auto put = coop::PlanContainerTake(body, {gun, 2, 80, 0});
    CHECK(put.taken == 0 && put.missing == 0 && put.removes.empty());

    CHECK(coop::TotalOf(body, gun) == 4 && coop::TotalOf(body, ammo) == 10 && coop::TotalOf(body, 0x999) == 0);
}

TEST(rounds_given_with_harmless_guns_are_taken_back_but_not_its_own)
{
    coop::GivenRounds given;
    CHECK(given.Empty());
    given.Add(0x8ED03, 500);
    given.Add(0x8ED03, 500);
    given.Add(0x20772, 500);
    given.Add(0, 500);
    given.Add(0x29377, -5);
    std::map<uint32_t, int32_t> has{{0x8ED03, 1012}, {0x20772, 300}};
    auto back = given.TakeBack([&](uint32_t ammo) { return has.count(ammo) ? has[ammo] : 0; });
    CHECK((back == std::vector<std::pair<uint32_t, int32_t>>{{0x8ED03, 1000}, {0x20772, 300}}));
    CHECK(given.Empty());
    CHECK(given.TakeBack([](uint32_t) { return 99; }).empty());
    for (uint32_t i = 1; i <= coop::GivenRounds::kMaxKinds + 5; ++i)
        given.Add(i, 1);
    given.Add(1, INT32_MAX);
    auto many = given.TakeBack([](uint32_t) { return INT32_MAX; });
    CHECK(many.size() == coop::GivenRounds::kMaxKinds && many[0].second == INT32_MAX);
}

TEST(container_changes_reach_the_host_and_contents_reach_the_friend)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; })));

    const uint32_t box = 0x1062A9;
    buddy.ViewContainer(box);
    CHECK((RunUntil({&host, &buddy}, [&] { return host.ViewedContainers() == std::vector<uint32_t>{box}; })));
    const std::vector<ItemCount> hostHas{{0x15169, 3}};
    host.SetContainerContents(box, hostHas);
    std::vector<ItemCount> fixes;
    buddy.LookAtContainer({{0x15169, 1}});
    CHECK((RunUntil({&host, &buddy}, [&] { fixes = buddy.LookAtContainer({{0x15169, 1}}); return !fixes.empty(); })));
    CHECK((fixes == (std::vector<ItemCount>{{0x15169, 2}})));
    buddy.ContainerSettled(hostHas);

    buddy.LookAtContainer({});
    std::vector<coop::Coop::ItemChangeFrom> asked;
    CHECK((RunUntil({&host, &buddy}, [&] {
        for (auto& c : host.TakeContainerChanges())
            asked.push_back(c);
        return !asked.empty();
    })));
    CHECK((asked.size() == 1 && asked[0].playerId == 1 && asked[0].change.change == ItemCount{0x15169, -3}));
    host.ContainerChangeDone(asked[0].playerId, asked[0].change.ref, asked[0].change.seq, {0x15169, -1});
    std::vector<ItemCount> refunds;
    CHECK((RunUntil({&host, &buddy}, [&] { refunds = buddy.TakeItemRefunds(); return !refunds.empty(); })));
    CHECK((refunds.size() == 1 && refunds[0] == ItemCount{0x15169, -1}));

    buddy.ViewContainer(0);
    CHECK((RunUntil({&host, &buddy}, [&] { return host.ViewedContainers().empty(); })));
    buddy.Stop();
    host.Stop();
}

TEST(a_friend_joining_again_sees_the_hosts_box_contents)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    const uint32_t box = 0x1062A9;
    const std::vector<ItemCount> hostHas{{0x15169, 3}};
    for (int round = 0; round < 2; ++round)
    {
        CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
        CHECK((RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; })));
        buddy.ViewContainer(box);
        CHECK((RunUntil({&host, &buddy}, [&] { return host.ViewedContainers() == std::vector<uint32_t>{box}; })));
        host.SetContainerContents(box, hostHas);
        std::vector<ItemCount> fixes;
        buddy.LookAtContainer({{0x15169, 1}});
        CHECK((RunUntil({&host, &buddy}, [&] { fixes = buddy.LookAtContainer({{0x15169, 1}}); return !fixes.empty(); })));
        CHECK((fixes == (std::vector<ItemCount>{{0x15169, 2}})));
        buddy.ContainerSettled(hostHas);
        buddy.LookAtContainer({});
        std::vector<coop::Coop::ItemChangeFrom> asked;
        CHECK((RunUntil({&host, &buddy}, [&] {
            for (auto& c : host.TakeContainerChanges())
                asked.push_back(c);
            return !asked.empty();
        })));
        host.ContainerChangeDone(asked[0].playerId, asked[0].change.ref, asked[0].change.seq, asked[0].change.change);
        buddy.Stop();
        CHECK((RunUntil({&host, &buddy}, [&] { return host.ViewedContainers().empty(); })));
    }
    host.Stop();
}

TEST(item_messages_round_trip_and_checks)
{
    auto decodes = [](const ItemStates& in, ItemStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::ItemStates && Decode(r, out);
    };
    ItemStates in{{{0x171CAA, 0x171CE0, 1, true, -73107, 1302, 8891}, {0xFF00131C, 0x15169, 2, false, 1, 2, 3}}};
    in.items[0].health = 45;
    in.items[0].mods = 5;
    ItemStates out;
    CHECK(decodes(in, out) && out.items.size() == 2 && out.items[1].ref == 0xFF00131C && out.items[1].count == 2 &&
        !out.items[1].present && out.items[0].x == -73107.0f && out.items[0].health == 45 && out.items[0].mods == 5 &&
        out.items[1].health == kNoCondition && out.items[1].mods == 0);
    CHECK(!decodes(ItemStates{}, out));
    for (int i = 0; i < 7; ++i)
    {
        ItemStates m = in;
        if (i == 0) m.items[1].ref = m.items[0].ref;
        if (i == 1) m.items[1].ref = 0;
        if (i == 2) m.items[1].base = 0;
        if (i == 3) m.items[1].count = 0;
        if (i == 4) m.items[1].count = kMaxItemCount + 1;
        if (i == 5) m.items[0].health = 101;
        if (i == 6) m.items[0].mods = 8;
        CHECK(!decodes(m, out));
    }
    Bytes b = Encode(ItemDrop{0x15169, 2, 1, 2, 3});
    Reader r(b);
    MsgType t;
    ItemDrop drop;
    CHECK(r.Type(t) && t == MsgType::ItemDrop && Decode(r, drop) && drop.base == 0x15169 && drop.count == 2 &&
        drop.z == 3 && drop.health == kNoCondition);
    Bytes gb = Encode(ItemDrop{0x4332, 1, 1, 2, 3, 30, 3});
    Reader gr(gb);
    CHECK(gr.Type(t) && Decode(gr, drop) && drop.health == 30 && drop.mods == 3);
    Bytes bad = Encode(ItemDrop{0x4332, 1, 1, 2, 3, 200});
    Reader br(bad);
    CHECK(br.Type(t) && !Decode(br, drop));
    Bytes turned = Encode(ItemDrop{0x4332, 1, 1, 2, 3, 30, 3, 0, 0.5f, -1, 3, 77});
    Reader dr(turned);
    CHECK(dr.Type(t) && Decode(dr, drop) && drop.rx == 0.5f && drop.ry == -1 && drop.rz == 3 && drop.seq == 77);
    Bytes answer = Encode(ItemDropped{77, 0xFF001400});
    Reader ar(answer);
    ItemDropped dropped;
    CHECK(ar.Type(t) && t == MsgType::ItemDropped && Decode(ar, dropped) && dropped.seq == 77 &&
        dropped.ref == 0xFF001400);
    Bytes refused = Encode(ItemDropped{78, 0});
    Reader fr(refused);
    CHECK(fr.Type(t) && Decode(fr, dropped) && dropped.seq == 78 && dropped.ref == 0);
    Bytes badMods = Encode(ItemDrop{0x4332, 1, 1, 2, 3, 30, 9});
    Reader bm(badMods);
    CHECK(bm.Type(t) && !Decode(bm, drop));
    Bytes tb = Encode(ItemTake{0x171CAA, 0x171CE0, 1});
    Reader tr(tb);
    ItemTake take;
    CHECK(tr.Type(t) && t == MsgType::ItemTake && Decode(tr, take) && take.ref == 0x171CAA &&
        take.health == kNoCondition && take.mods == 0);
    Bytes gt = Encode(ItemTake{0xFF001400, 0x4332, 1, 30, 7});
    Reader gtr(gt);
    CHECK(gtr.Type(t) && Decode(gtr, take) && take.health == 30 && take.mods == 7);
    Bytes badTake = Encode(ItemTake{0xFF001400, 0x4332, 1, 30, 8});
    Reader btr(badTake);
    CHECK(btr.Type(t) && !Decode(btr, take));
}

TEST(friend_items_follow_the_host_and_send_own_pickups_and_drops)
{
    using coop::LocalItem;
    coop::FriendItems items;
    const LocalItem can{0x171CAA, 0x171CE0, 1, true, 0, 0, 0, true};

    LocalItem leftover{0xFF000100, 0x15169, 1, true, 5, 5, 0, true};
    auto a = items.Look({can, leftover});
    CHECK(a.drops.empty() && a.remove == std::vector<uint32_t>{0xFF000100});

    items.Heard({0x171CAA, 0x171CE0, 1, false, 0, 0, 0});
    a = items.Look({can});
    CHECK(a.remove == std::vector<uint32_t>{0x171CAA});
    LocalItem hiddenCan = can;
    hiddenCan.present = false;
    a = items.Look({hiddenCan});
    CHECK(a.takes.empty());
    a = items.Look({});
    CHECK(a.takes.empty());

    LocalItem bottle{0x172217, 0x32EFE, 1, true, 10, 0, 0, true};
    items.Heard({0x172217, 0x32EFE, 1, true, 10, 0, 0});
    a = items.Look({bottle});
    CHECK(a.takes.empty() && a.remove.empty());
    bottle.present = false;
    a = items.Look({bottle});
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0x172217 && a.takes[0].base == 0x32EFE && a.remove.empty());
    a = items.Look({bottle});
    CHECK(a.takes.empty());

    LocalItem ammo{0x177D3C, 0x4240, 24, true, 0, 10, 0, true};
    items.Look({ammo});
    ammo.present = false;
    ammo.count = 1;
    a = items.Look({ammo});
    CHECK(a.takes.size() == 1 && a.takes[0].count == 24);

    items.Heard({0xFF00131C, 0x15169, 2, true, 100, 0, 0});
    a = items.Look({});
    CHECK(a.make.size() == 1 && a.make[0].ref == 0xFF00131C && a.make[0].count == 2);
    items.Made(0xFF00131C, 0xFF000200);
    LocalItem copy{0xFF000200, 0x15169, 2, true, 100, 0, 0, false};
    a = items.Look({copy});
    CHECK(a.make.empty() && a.remove.empty() && a.drops.empty() && a.move.empty());
    items.Heard({0xFF00131C, 0x15169, 2, true, 300, 0, 0});
    a = items.Look({copy});
    CHECK(a.move.size() == 1 && a.move[0].ref == 0xFF000200 && a.move[0].x == 300);
    items.Heard({0xFF00131C, 0x15169, 2, false, 300, 0, 0});
    a = items.Look({copy});
    CHECK(a.remove == std::vector<uint32_t>{0xFF000200} && items.Copies() == 0);

    LocalItem dropped{0xFF000300, 0x4240, 24, true, 7, 8, 9, true};
    a = items.Look({dropped});
    CHECK(a.drops.size() == 1 && a.drops[0].base == 0x4240 && a.drops[0].count == 24 && a.drops[0].x == 7 &&
        a.drops[0].seq == 1 && a.remove.empty());
    LocalItem distant{0xFF000400, 0x4240, 1, true, 900, 0, 0, false};
    a = items.Look({distant});
    CHECK(a.drops.empty() && a.remove == std::vector<uint32_t>{0xFF000400});

    LocalItem gun{0xFF000500, 0x4332, 1, true, 7, 8, 9, true};
    gun.health = 45;
    gun.mods = 2;
    a = items.Look({gun});
    CHECK(a.drops.size() == 1 && a.drops[0].health == 45 && a.drops[0].mods == 2);
    net::ItemState hostGun{0xFF001400, 0x4332, 1, true, 50, 0, 0};
    hostGun.health = 30;
    hostGun.mods = 7;
    items.Heard(hostGun);
    a = items.Look({});
    CHECK(a.make.size() == 1 && a.make[0].ref == 0xFF001400 && a.make[0].health == 30 && a.make[0].mods == 7);

    items.Made(0xFF001400, 0xFF000600);
    LocalItem gunCopy{0xFF000600, 0x4332, 1, true, 50, 0, 0, true};
    gunCopy.health = 30;
    gunCopy.mods = 7;
    a = items.Look({gunCopy});
    CHECK(a.takes.empty() && a.remove.empty());
    gunCopy.present = false;
    gunCopy.health = kNoCondition;
    gunCopy.mods = 0;
    a = items.Look({gunCopy});
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0xFF001400 && a.takes[0].health == 30 && a.takes[0].mods == 7);
    LocalItem placedGun{0x172300, 0x4332, 1, true, 60, 0, 0, true};
    placedGun.health = 55;
    placedGun.mods = 1;
    a = items.Look({placedGun});
    a = items.Look({});
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0x172300 && a.takes[0].health == 55 && a.takes[0].mods == 1);
}

TEST(item_pickups_and_drops_reach_the_host_and_items_reach_friends)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));

    net::ItemState stims{0xFF00131C, 0x15169, 2, true, 100, 0, 0};
    net::ItemState gun{0xFF001400, 0x4332, 1, true, 50, 0, 0};
    gun.health = 30;
    gun.mods = 4;
    host.SetWorldItems({stims, gun});
    coop::ItemActions a;
    buddy.LookAtItems({}, true);
    CHECK(RunUntil({&host, &buddy}, [&] { a = buddy.LookAtItems({}, true); return a.make.size() == 2; }));
    CHECK((a.make.size() == 2 && a.make[0].ref == 0xFF00131C && a.make[0].health == net::kNoCondition &&
        a.make[1].ref == 0xFF001400 && a.make[1].health == 30 && a.make[1].mods == 4));

    coop::LocalItem droppedGun{0xFF000310, 0x4332, 1, true, 7, 8, 9, true};
    droppedGun.health = 45;
    droppedGun.mods = 1;
    coop::LocalItem droppedAmmo{0xFF000300, 0x4240, 24, true, 7, 8, 9, true};
    buddy.LookAtItems({droppedAmmo, droppedGun}, true);
    std::vector<coop::Coop::ItemDropFrom> drops;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& d : host.TakeItemDrops())
            drops.push_back(d);
        return drops.size() >= 2;
    }));
    CHECK((drops.size() == 2 && drops[0].playerId == 1 && drops[0].drop.count == 24 &&
        drops[0].drop.health == net::kNoCondition && drops[1].drop.health == 45 && drops[1].drop.mods == 1));
    // the host's game placed the one and not the other: the first is now the friend's copy, the second is given back
    host.AnswerDrop(1, drops[0].drop.seq, 0xFF001500);
    host.AnswerDrop(1, drops[1].drop.seq, 0);
    std::vector<net::ItemCount> back;
    CHECK(RunUntil({&host, &buddy}, [&] {
        buddy.LookAtItems({droppedAmmo, droppedGun}, true);
        for (auto& r : buddy.TakeItemRefunds())
            back.push_back(r);
        return !back.empty();
    }));
    CHECK((back.size() == 1 && back[0].item == 0x4332 && back[0].count == 1 && back[0].health == 45 &&
        buddy.OurItemOf(0xFF001500) == 0xFF000300));

    host.SetWorldItems({});
    bool gone = false;
    CHECK(RunUntil({&host, &buddy}, [&] {
        auto acts = buddy.LookAtItems({}, true);
        gone = buddy.LookAtItems({}, true).make.empty();
        return gone;
    }));
    buddy.Stop();
    host.Stop();
}

TEST(item_copies_are_forgotten_when_a_save_loads)
{
    // Johnny Guitar's crashes +30D0D and +21896 (2026-12-23): after a load the friend deleted by the IDs its copies had before
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    net::ItemState stims{0xFF00131C, 0x15169, 2, true, 100, 0, 0};
    net::ItemState saved{0xFF001300, 0x15169, 1, true, 300, 0, 0};   // lay there when the host saved
    coop::ItemActions a;
    auto share = [&] {
        host.SetWorldItems({stims, saved});
        buddy.LookAtItems({}, true);
        CHECK(RunUntil({&host, &buddy}, [&] { a = buddy.LookAtItems({}, true); return a.make.size() == 2; }));
        buddy.ItemMade(0xFF00131C, 0xFF000310);
        buddy.ItemMade(0xFF001300, 0xFF000300);
        CHECK(buddy.OurItemOf(0xFF00131C) == 0xFF000310);
    };
    share();

    // both load: the friend deletes nothing by an old ID, hears nothing of the old items, and gets those of the save anew
    host.ForgetItems();
    buddy.ForgetItems();
    CHECK(buddy.OurItemOf(0xFF00131C) == 0 && buddy.HostItemOf(0xFF000310) == 0);
    std::vector<uint32_t> removed, made;
    auto look = [&] {
        auto got = buddy.LookAtItems({}, true);
        removed.insert(removed.end(), got.remove.begin(), got.remove.end());
        for (const net::ItemState& m : got.make)
            made.push_back(m.ref);
        return false;
    };
    const uint32_t before = GetTickCount();
    RunUntil({&host, &buddy}, [&] { look(); return GetTickCount() - before > coop::kItemResendMs + 200; });
    CHECK(removed.empty() && made.empty());   // the host says nothing until it has looked
    host.SetWorldItems({saved});
    CHECK(RunUntil({&host, &buddy}, [&] { look(); return !made.empty(); }));
    CHECK(removed.empty() && made == std::vector<uint32_t>{0xFF001300});
    buddy.ItemMade(0xFF001300, 0xFF000310);   // the new copy may well get an old one's ID

    // the host loads and the friend keeps its world: its copy of what is gone goes, as what it was
    host.SetWorldItems({stims, saved});
    CHECK(RunUntil({&host, &buddy}, [&] { a = buddy.LookAtItems({}, true); return a.make.size() == 1; }));
    buddy.ItemMade(0xFF00131C, 0xFF000320);
    host.ForgetItems();
    host.SetWorldItems({saved});
    CHECK(RunUntil({&host, &buddy}, [&] { a = buddy.LookAtItems({}, true); return !a.remove.empty(); }));
    CHECK(a.remove == std::vector<uint32_t>{0xFF000320} && a.removeKinds.at(0xFF000320) == 0x15169);
    CHECK(buddy.OurItemOf(0xFF001300) == 0xFF000310);
    buddy.Stop();
    host.Stop();
}

TEST(item_copies_in_the_save_are_known_again_after_a_load)
{
    using coop::LocalItem;
    const net::ItemState host1{0xFF001300, 0x15169, 1, true, 100, 0, 0}, host2{0xFF001301, 0x15169, 1, true, 500, 0, 0},
        host3{0xFF001302, 0x15169, 1, true, 900, 0, 0};
    const LocalItem saved{0xFF000300, 0x15169, 1, true, 100, 0, 0, true};
    LocalItem other{0xFF000301, 0x4332, 1, true, 500, 0, 0, true};    // its ID went to another kind of item
    LocalItem moved{0xFF000302, 0x15169, 1, true, 5000, 0, 0, true};   // the same kind, but elsewhere
    auto loaded = [&] {
        coop::FriendItems items;
        items.Look({}, true, 1000);
        for (const auto& h : {host1, host2, host3})
            items.Heard(h, 1000);
        items.Look({}, true, 1500);
        items.Made(0xFF001300, 0xFF000300);
        items.Made(0xFF001301, 0xFF000301);
        items.Made(0xFF001302, 0xFF000302);
        LocalItem b = other, c = moved;
        b.base = 0x15169;
        c.x = 900;
        items.Look({saved, b, c}, true, 2000);
        items.Loading();
        return items;
    };

    // the copy in the save stays; what only has the ID of one goes, and the host's items are made anew
    coop::FriendItems items = loaded();
    auto a = items.Look({saved, other, moved}, false, 10000);
    CHECK((a.remove == std::vector<uint32_t>{0xFF000301, 0xFF000302} && a.make.empty() && a.takes.empty()));
    CHECK(items.OurRefOf(0xFF001300) == 0xFF000300 && items.OurRefOf(0xFF001301) == 0);
    for (const auto& h : {host1, host2, host3})
        items.Heard(h, 10100);
    a = items.Look({saved}, true, 10500);
    CHECK(a.remove.empty() && a.make.size() == 2);

    // gone in the host's game after the load: the copy in our save goes too
    items = loaded();
    items.Look({saved}, false, 10000);
    net::ItemState gone = host1;
    gone.present = false;
    items.Heard(gone, 10100);
    a = items.Look({saved}, true, 10500);
    CHECK(a.remove == std::vector<uint32_t>{0xFF000300} && a.removeKinds.at(0xFF000300) == 0x15169);

    // the host never speaks of it
    items = loaded();
    items.Look({saved}, false, 10000);
    CHECK(items.Look({saved}, true, 12000).remove.empty());
    CHECK(items.Look({saved}, true, 10001 + coop::kHostItemStaleMs).remove == std::vector<uint32_t>{0xFF000300});

    // copies that aren't in the save: nothing is deleted by their IDs, now or when the host says they are gone
    items = loaded();
    CHECK(items.Look({}, false, 10000).remove.empty());
    items.Heard(gone, 10100);
    CHECK(items.Look({}, true, 10500).remove.empty());
    // long after the load the same ID is our player's own drop, not the old copy
    items.Look({}, true, 10000 + coop::kKnowAgainMs);
    a = items.Look({saved}, true, 10500 + coop::kKnowAgainMs);
    CHECK(a.drops.size() == 1 && a.remove.empty());
}

TEST(friend_items_real_pickups_and_quick_drops)
{
    using coop::LocalItem;
    coop::FriendItems items;
    items.Look({});

    items.Heard({0xFF00131C, 0x15169, 3, true, 100, 0, 0});
    auto a = items.Look({});
    CHECK(a.make.size() == 1);
    items.Made(0xFF00131C, 0xFF000200);
    LocalItem copy{0xFF000200, 0x15169, 3, true, 100, 0, 0, true};
    items.Look({copy});
    a = items.Look({});
    CHECK((a.takes.size() == 1 && a.takes[0].ref == 0xFF00131C && a.takes[0].count == 3 && a.takes[0].base == 0x15169));
    a = items.Look({});
    CHECK(a.takes.empty());

    LocalItem bottle{0x172217, 0x32EFE, 1, true, 10, 0, 0, true};
    items.Look({bottle});
    a = items.Look({}, false);
    CHECK(a.takes.empty());
    LocalItem distantBottle{0x172218, 0x32EFE, 1, true, 5000, 0, 0, false};
    items.Look({distantBottle});
    a = items.Look({});
    CHECK(a.takes.empty());

    LocalItem drop{0xFF000300, 0x4240, 5, false, 7, 8, 9, true};
    a = items.Look({drop});
    CHECK(a.drops.empty());
    drop.present = true;
    a = items.Look({drop});
    CHECK((a.drops.size() == 1 && a.drops[0].count == 5 && a.remove.empty()));
    drop.present = false;
    a = items.Look({drop});
    CHECK(a.drops.empty());
    a = items.Look({{0xFF000301, 0x4240, 1, true, 1, 1, 1, true}, {0xFF000302, 0x4241, 1, true, 2, 2, 2, true},
        {0xFF000303, 0x15169, 2, true, 3, 3, 3, true}});
    CHECK(a.drops.size() == 3);
    // a kind made while playing is ours alone: not sent, and left where it lies rather than lost
    a = items.Look({{0xFF000304, 0xFF000050, 1, true, 1, 1, 1, true}});
    CHECK(a.drops.empty() && a.remove.empty());
}

TEST(friend_item_copy_under_a_reused_id_is_not_our_drop)
{
    using coop::LocalItem;
    coop::FriendItems items;
    items.Look({});
    // our player drops: sent; it is gone here at once (not to our player)
    LocalItem drop{0xFF000300, 0xCCEF2, 1, true, 7, 8, 9, true};
    items.Holding({});
    auto a = items.Look({drop});
    CHECK(a.drops.size() == 1 && a.remove.empty());
    items.Holding({});
    a = items.Look({});
    CHECK(a.takes.empty() && a.notTaken.size() == 1);
    items.Dropped(1, 0xFF001389);
    // the host's item arrives, and the game gives our copy of it the ID it freed
    items.Heard({0xFF001389, 0xCCEF2, 1, true, 7, 8, 9});
    a = items.Look({});
    CHECK(a.make.size() == 1);
    items.Made(0xFF001389, 0xFF000300);
    a = items.Look({drop});
    CHECK(a.drops.empty() && a.remove.empty() && items.OurRefOf(0xFF001389) == 0xFF000300);
    a = items.Look({drop});
    CHECK(a.drops.empty() && a.remove.empty() && a.make.empty());
}

TEST(friend_item_shown_again_when_the_host_keeps_it_after_our_pickup)
{
    using coop::LocalItem;
    coop::FriendItems items;
    items.Look({}, true, 0);
    items.Heard({0xFF001392, 0xCCEF2, 1, true, 7, 8, 9}, 100);
    auto a = items.Look({}, true, 100);
    CHECK(a.make.size() == 1);
    items.Made(0xFF001392, 0xFF0013A8);
    LocalItem copy{0xFF0013A8, 0xCCEF2, 1, true, 7, 8, 9, true};
    items.Look({copy}, true, 200);
    a = items.Look({}, true, 700);
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0xFF001392);
    // the host's game picked it up first, then gave the ID to a new drop of its own before saying it was gone
    items.Heard({0xFF001392, 0xCCEF2, 1, true, 50, 0, 0}, 1500);
    a = items.Look({}, true, 1500);
    CHECK(a.make.empty());
    items.Heard({0xFF001392, 0xCCEF2, 1, true, 50, 0, 0}, 4800);
    a = items.Look({}, true, 4800);
    CHECK(a.make.size() == 1 && a.make[0].x == 50);
}

TEST(friend_items_go_by_what_our_player_holds)
{
    using coop::LocalItem;
    coop::FriendItems items;
    std::map<uint32_t, int32_t> held{{0xCCEF2, 5}};
    items.Holding(held);
    items.Look({});

    // a new item our player didn't drop (a script in our game alone): removed here, not sent
    LocalItem placed{0xFF000300, 0xCCEF2, 1, true, 7, 8, 9, true};
    items.Holding(held);
    auto a = items.Look({placed});
    CHECK(a.drops.empty() && a.notDropped.size() == 1 && a.remove == std::vector<uint32_t>{0xFF000300});
    items.Holding(held);
    a = items.Look({});

    // our player drops one: sent
    held[0xCCEF2] = 4;
    items.Holding(held);
    LocalItem drop{0xFF000301, 0xCCEF2, 1, true, 7, 8, 9, true};
    a = items.Look({drop});
    CHECK(a.drops.size() == 1 && a.remove.empty());
    // still there a look later, not answered yet: not sent again
    items.Holding(held);
    a = items.Look({drop});
    CHECK(a.drops.empty());
    items.Holding(held);
    items.Look({});

    // an item of the host's goes near us without our player gaining it (an NPC took it): not a pick-up
    LocalItem bottle{0x172217, 0x32EFE, 1, true, 10, 0, 0, true};
    items.Heard({0x172217, 0x32EFE, 1, true, 10, 0, 0}, 1);
    items.Holding(held);
    items.Look({bottle}, true, 1);
    bottle.present = false;
    items.Holding(held);
    a = items.Look({bottle}, true, 2);
    CHECK(a.takes.empty() && a.notTaken.size() == 1);
    // once the host says it's still there, it is switched on again here
    items.Heard({0x172217, 0x32EFE, 1, true, 10, 0, 0}, 3);
    items.Holding(held);
    a = items.Look({bottle}, true, 3);
    items.Heard({0x172217, 0x32EFE, 1, true, 10, 0, 0}, 4);
    items.Holding(held);
    a = items.Look({bottle}, true, 4);
    CHECK(a.enable == std::vector<uint32_t>{0x172217});

    // our player picks one up and drops another of the same kind between two looks: both count
    LocalItem stim{0x172300, 0xCCEF2, 1, true, 20, 0, 0, true};
    items.Heard({0x172300, 0xCCEF2, 1, true, 20, 0, 0}, 5);
    items.Holding(held);
    items.Look({stim}, true, 5);
    stim.present = false;
    LocalItem dropped{0xFF000302, 0xCCEF2, 1, true, 7, 8, 9, true};
    items.Holding(held);
    a = items.Look({stim, dropped}, true, 6);
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0x172300 && a.drops.size() == 1);
}

TEST(item_angles_and_moves_round_trip_and_checks)
{
    MsgType t;
    ItemStates states;
    Bytes sb = Encode(ItemStates{{{0x171CAA, 0x171CE0, 1, true, 1, 2, 3, 0.5f, -1.5f, 3.1f, true}}});
    Reader sr(sb);
    CHECK(sr.Type(t) && Decode(sr, states) && states.items.size() == 1 && states.items[0].held &&
        states.items[0].present && states.items[0].ry == -1.5f && states.items[0].rz == 3.1f);
    Bytes bent = Encode(ItemStates{{{0x171CAA, 0x171CE0, 1, true, 1, 2, 3, 0, 0, 100.f}}});
    Reader br(bent);
    CHECK(br.Type(t) && !Decode(br, states));

    ItemMoves moves;
    Bytes mb = Encode(ItemMoves{{{0x171CAA, 10, 20, 30, 0, 1.5f, -0.5f, true}, {0xFF00131C, 1, 2, 3}}});
    Reader mr(mb);
    CHECK(mr.Type(t) && t == MsgType::ItemMoves && Decode(mr, moves) && moves.moves.size() == 2 &&
        moves.moves[0].held && moves.moves[0].ry == 1.5f && moves.moves[1].ref == 0xFF00131C && !moves.moves[1].held);
    auto bad = [&](const ItemMoves& m) {
        Bytes b = Encode(m);
        Reader r(b);
        return r.Type(t) && !Decode(r, moves);
    };
    CHECK(bad(ItemMoves{}));
    CHECK(bad(ItemMoves{{{0x171CAA, 1, 2, 3}, {0x171CAA, 4, 5, 6}}}));
    CHECK(bad(ItemMoves{{{0, 1, 2, 3}}}));
    CHECK(bad(ItemMoves{{{0x14, 1, 2, 3}}}));
    CHECK(bad(ItemMoves{{{0x171CAA, 1, 2, 3, 0, 0, -9.f}}}));
    CHECK(bad(ItemMoves{{{0x171CAA, 1, 2, 3e8f}}}));
    std::vector<ItemMove> many(kMaxItemMovesPerMessage + 1);
    for (size_t i = 0; i < many.size(); ++i)
        many[i].ref = 0x100 + static_cast<uint32_t>(i);
    Bytes cut = Encode(ItemMoves{many});
    Reader cr(cut);
    CHECK(cr.Type(t) && Decode(cr, moves) && moves.moves.size() == kMaxItemMovesPerMessage);
    Bytes longer = Encode(ItemMoves{{{0x171CAA, 1, 2, 3}}});
    longer.push_back(0);
    Reader lr(longer);
    CHECK(lr.Type(t) && !Decode(lr, moves));
}

TEST(friend_items_send_our_own_moves_and_follow_the_hosts)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, false};
    items.Heard({0x171CAA, 0x171CE0, 1, true, 100, 0, 0}, 1000);
    auto a = items.Look({can}, true, 1000);
    CHECK(a.moved.empty() && a.move.empty());

    can.byMe = true;
    can.x = 160;
    can.ry = 1.5f;
    a = items.Look({can}, true, 1500);
    CHECK((a.moved.size() == 1 && a.moved[0].ref == 0x171CAA && a.moved[0].x == 160 && a.moved[0].ry == 1.5f &&
        !a.moved[0].held && a.move.empty()));
    can.x = 170;
    a = items.Look({can}, true, 2000);
    CHECK(a.moved.size() == 1 && a.moved[0].x == 170 && a.move.empty());
    a = items.Look({can}, true, 2500);
    CHECK(a.moved.empty() && a.move.empty());
    items.Heard({0x171CAA, 0x171CE0, 1, true, 170, 0, 0, 0, 1.5f, 0}, 3000);
    a = items.Look({can}, true, 2000 + coop::kOwnItemMs);
    a = items.Look({can}, true, 2500 + coop::kOwnItemMs);
    CHECK(a.moved.empty() && a.move.empty());

    items.Heard({0x171CAA, 0x171CE0, 1, true, 170, 0, 0, 1.6f, 1.5f, 0}, 6000);
    a = items.Look({can}, true, 6000);
    CHECK((a.move.size() == 1 && a.move[0].rx == 1.6f && a.move[0].ry == 1.5f && a.moved.empty()));
    can.rx = 1.6f;
    can.following = true;
    items.Heard({0x171CAA, 0x171CE0, 1, true, 170, 0, 0, 1.7f, 1.5f, 0}, 6500);
    a = items.Look({can}, true, 6500);
    CHECK(a.move.empty() && a.moved.empty());
    can.x = 400;
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0, 1.6f, 1.5f, 0}, 7000);
    a = items.Look({can}, true, 7000);
    CHECK(a.moved.empty());
    can.following = false;

    can.held = true;
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0, 1.6f, 1.5f, 0}, 8000);
    a = items.Look({can}, true, 8000);
    CHECK(a.moved.size() == 1 && a.moved[0].held && a.moved[0].x == 400);
    a = items.Look({can}, true, 8500);
    CHECK(a.moved.empty());
    a = items.Look({can}, true, 8000 + coop::kHeldResendMs);
    CHECK(a.moved.size() == 1 && a.moved[0].held);
    can.x = 500;
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0, 1.6f, 1.5f, 0}, 10500);
    a = items.Look({can}, true, 10500);
    CHECK(a.moved.size() == 1 && a.moved[0].x == 500);
    can.held = false;
    a = items.Look({can}, true, 11000);
    CHECK(a.moved.size() == 1 && !a.moved[0].held && a.move.empty());

    LocalItem bottle{0x172217, 0x32EFE, 1, true, 0, 0, 0, false};
    items.Heard({0x172217, 0x32EFE, 1, true, 0, 0, 50, 0, 0, 0, true}, 20000);
    a = items.Look({bottle}, true, 20000);
    CHECK(a.move.size() == 1 && a.move[0].held && a.move[0].z == 50);
    bottle.z = 50;
    bottle.following = true;
    a = items.Look({bottle}, true, 20500);
    CHECK(a.move.empty() && a.moved.empty());
    items.Heard({0x172217, 0x32EFE, 1, true, 0, 0, 60, 0, 0, 0, true}, 20800);
    a = items.Look({bottle}, true, 20800);
    CHECK(a.move.size() == 1 && a.move[0].held && a.move[0].z == 60);
    items.Heard({0x172217, 0x32EFE, 1, true, 0, 0, 50}, 21000);
    a = items.Look({bottle}, true, 21000);
    CHECK(a.move.size() == 1 && !a.move[0].held);
    a = items.Look({bottle}, true, 21500);
    CHECK(a.move.empty());

    bottle.x = 900;
    bottle.following = false;
    a = items.Look({bottle}, false, 22000);
    CHECK(a.moved.empty());

    LocalItem weed{0x178A81, 0xCD5AE, 1, true, 0, 0, 9000, false};
    items.Heard({0x178A81, 0xCD5AE, 1, true, 0, 0, 9448}, 30000);
    a = items.Look({weed}, true, 30000);
    CHECK(a.move.size() == 1);
    weed.z = 8400;
    weed.following = true;
    a = items.Look({weed}, true, 31000);
    CHECK(a.move.empty() && a.moved.empty());
    weed.following = false;
    a = items.Look({weed}, true, 30000 + coop::kHostItemStaleMs + 1);
    CHECK(a.move.empty() && a.moved.empty());
    items.Heard({0x178A81, 0xCD5AE, 1, true, 0, 0, 9448}, 40000);
    a = items.Look({weed}, true, 40000);
    CHECK(a.move.size() == 1 && a.move[0].z == 9448);
}

TEST(friend_items_moved_in_our_game_alone_go_back_and_are_not_sent)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, true};
    items.Heard({0x171CAA, 0x171CE0, 1, true, 100, 0, 0}, 1000);
    items.Look({can}, true, 1000);

    // our game's physics moved it, no player of ours: the host's place holds
    can.x = 200;
    auto a = items.Look({can}, true, 1500);
    CHECK(a.moved.empty() && a.move.size() == 1 && a.move[0].x == 100);
    a = items.Look({can}, true, 2000);
    CHECK(a.moved.empty() && a.move.empty());
    // it won't stay there: a few tries, then left alone until the host's item moves or ours lies right again
    size_t tries = 1;
    for (uint32_t word = 4000; word < 40000; word += 3000)
    {
        items.Heard({0x171CAA, 0x171CE0, 1, true, 100, 0, 0}, word);
        a = items.Look({can}, true, word);
        CHECK(a.moved.empty());
        tries += a.move.size();
    }
    CHECK(tries == coop::kMaxFollowTries);
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0}, 41000);
    a = items.Look({can}, true, 41000);
    CHECK(a.move.size() == 1 && a.move[0].x == 400);
    can.x = 400;
    items.Look({can}, true, 41500);
    can.x = 500;
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0}, 44000);
    a = items.Look({can}, true, 44000);
    CHECK(a.move.size() == 1);

    // near our walking player, but it already lay elsewhere than the host's: not our player's doing
    can.byMe = true;
    can.x = 560;
    a = items.Look({can}, true, 44500);
    CHECK(a.moved.empty());
}

TEST(friend_item_the_host_let_go_of_is_followed_until_it_lies_still)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, true};
    auto word = [&](float x, bool held, uint32_t at) {
        net::ItemState s{0x171CAA, 0x171CE0, 1, true, x, 0, 0};
        s.held = held;
        items.Heard(s, at);
        auto a = items.Look({can}, true, at);
        if (!a.move.empty())
            can.x = a.move.back().x;
        return a.move.size();
    };
    CHECK(word(100, false, 1000) == 0);
    CHECK(word(150, true, 1500) == 1);
    CHECK(word(200, false, 2000) == 1);   // let go of
    CHECK(word(216, false, 2500) == 1);   // still rolling: near enough is not enough
    CHECK(word(225, false, 5500) == 1);   // where it came to rest
    CHECK(can.x == 225);
    CHECK(word(225, false, 8500) == 0);   // it lies still there: done
    // from then on it is near enough as any other item
    can.x = 235;
    CHECK(word(225, false, 11500) == 0);
    CHECK(word(235, false, 14500) == 0);
}

TEST(friend_copy_made_while_the_hosts_item_falls_goes_where_it_comes_to_rest)
{
    using coop::LocalItem;
    coop::FriendItems items;
    const uint32_t hosts = 0xFF001389, ours = 0xFF000300;
    items.Heard({hosts, 0x171CE0, 1, true, 100, 0, 28}, 1000);
    CHECK(items.Look({}, true, 1000).make.size() == 1);
    items.Made(hosts, ours);
    LocalItem can{ours, 0x171CE0, 1, true, 100, 0, 28, true};
    CHECK(items.Look({can}, true, 1500).move.empty());
    can.z = 20;   // it fell on in our game too, but not as far
    items.Heard({hosts, 0x171CE0, 1, true, 100, 0, 8}, 2000);
    auto a = items.Look({can}, true, 2000);
    CHECK((a.move.size() == 1 && a.move[0].ref == ours && a.move[0].z == 8));
    can.z = 8;
    items.Heard({hosts, 0x171CE0, 1, true, 100, 0, 8}, 5000);
    CHECK(items.Look({can}, true, 5000).move.empty());
    can.z = 20;   // from then on it is near enough as any other item
    items.Heard({hosts, 0x171CE0, 1, true, 100, 0, 8}, 8000);
    CHECK(items.Look({can}, true, 8000).move.empty());
}

TEST(friend_item_leads_until_it_lies_still_and_then_heeds_newer_words_only)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, true};
    items.Heard({0x171CAA, 0x171CE0, 1, true, 100, 0, 0}, 1000);
    items.Look({can}, true, 1000);
    can.held = true;
    can.x = 200;
    auto a = items.Look({can}, true, 1500);
    CHECK(a.moved.size() == 1 && a.moved[0].held);
    can.held = false;
    can.x = 300;   // thrown
    a = items.Look({can}, true, 2000);
    CHECK(a.moved.size() == 1 && !a.moved[0].held);
    // the host's word is behind: it doesn't pull it back
    items.Heard({0x171CAA, 0x171CE0, 1, true, 200, 0, 0}, 2400);
    a = items.Look({can}, true, 2500);
    CHECK(a.move.empty());
    a = items.Look({can}, true, 2000 + coop::kOwnItemMs);
    CHECK(a.move.empty() && a.moved.empty());
    a = items.Look({can}, true, 2500 + coop::kOwnItemMs);   // no longer ours, and the word is still the old one
    CHECK(a.move.empty() && a.moved.empty());
    items.Heard({0x171CAA, 0x171CE0, 1, true, 200, 0, 0}, 2500 + coop::kOwnItemMs + coop::kLedWordMs);
    a = items.Look({can}, true, 2600 + coop::kOwnItemMs + coop::kLedWordMs);   // the host's game decided otherwise
    CHECK(a.move.size() == 1 && a.move[0].x == 200);

    // one that never lies still is led for so long only
    coop::FriendItems rolling;
    LocalItem ball{0x171CAB, 0x171CE0, 1, true, 100, 0, 0, true};
    rolling.Heard({0x171CAB, 0x171CE0, 1, true, 100, 0, 0}, 1000);
    rolling.Look({ball}, true, 1000);
    ball.held = true;
    rolling.Look({ball}, true, 1500);
    ball.held = false;
    size_t sent = 0;
    for (uint32_t t = 2000; t < 30000; t += 500)
    {
        ball.x += 20;
        if (t % 3000 == 0)
            rolling.Heard({0x171CAB, 0x171CE0, 1, true, ball.x, 0, 0}, t);
        sent += rolling.Look({ball}, true, t).moved.size();
    }
    CHECK(sent <= coop::kMaxLooseMs / 500 + 1);
}

TEST(friend_lets_go_of_what_the_host_carries)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, true};
    items.Heard({0x171CAA, 0x171CE0, 1, true, 100, 0, 0}, 1000);
    items.Look({can}, true, 1000);
    can.held = true;
    auto a = items.Look({can}, true, 1500);
    CHECK(a.moved.size() == 1 && !a.letGo);
    items.Heard({0x171CAA, 0x171CE0, 1, true, 150, 0, 60, 0, 0, 0, true}, 1900);
    a = items.Look({can}, true, 2000);
    CHECK(a.letGo && a.moved.empty() && a.move.size() == 1 && a.move[0].x == 150 && a.move[0].held);
    can.held = false;
    a = items.Look({can}, true, 2500);
    CHECK(!a.letGo && a.moved.empty());
}

TEST(friend_drop_stays_and_becomes_the_copy_of_the_hosts)
{
    using coop::LocalItem;
    coop::FriendItems items;
    items.Look({}, true, 1000);
    LocalItem drop{0xFF000300, 0xCCEF2, 2, true, 7, 8, 90, true};
    drop.rz = 1;
    auto a = items.Look({drop}, true, 1500);
    CHECK(a.drops.size() == 1 && a.drops[0].z == 90 && a.drops[0].rz == 1 && a.drops[0].seq == 1 && a.remove.empty());
    drop.z = 0;   // it fell to the ground
    a = items.Look({drop}, true, 2000);
    CHECK(a.drops.empty() && a.moved.empty() && a.remove.empty());
    items.Dropped(1, 0xFF001389, 2100);
    CHECK(items.OurRefOf(0xFF001389) == 0xFF000300 && items.HostRefOf(0xFF000300) == 0xFF001389);
    a = items.Look({drop}, true, 2150);   // nothing said of it yet
    CHECK(a.moved.empty() && a.remove.empty() && a.make.empty() && a.drops.empty());
    items.Heard({0xFF001389, 0xCCEF2, 2, true, 7, 8, 60}, 2200);
    a = items.Look({drop}, true, 2500);
    CHECK(a.make.empty() && a.remove.empty() && a.move.empty() && a.moved.size() == 1 && a.moved[0].z == 0 &&
        a.moved[0].ref == 0xFF001389);
    a = items.Look({drop}, true, 3000);
    CHECK(a.moved.empty() && a.move.empty());
    // picked up later: an ordinary pick-up
    drop.present = false;
    a = items.Look({drop}, true, 9000);
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0xFF001389 && a.takes[0].count == 2);
}

TEST(friend_drop_picked_up_or_refused_before_the_hosts_answer)
{
    using coop::LocalItem;
    // picked up again at once: the host hears of it once it has said which item it is
    coop::FriendItems items;
    std::map<uint32_t, int32_t> held{{0xCCEF2, 5}};
    auto look = [&](std::vector<LocalItem> l, uint32_t now) { items.Holding(held); return items.Look(l, true, now); };
    look({}, 1000);
    held[0xCCEF2] = 4;
    LocalItem drop{0xFF000300, 0xCCEF2, 1, true, 7, 8, 9, true};
    auto a = look({drop}, 1500);
    CHECK(a.drops.size() == 1);
    held[0xCCEF2] = 5;
    a = look({}, 2000);
    CHECK(a.takes.empty() && a.notTaken.empty());
    items.Dropped(1, 0xFF001389, 2100);
    items.Heard({0xFF001389, 0xCCEF2, 1, true, 7, 8, 9}, 2200);
    a = look({}, 2500);
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0xFF001389 && a.takes[0].base == 0xCCEF2 && a.make.empty());
    items.Heard({0xFF001389, 0xCCEF2, 1, false, 7, 8, 9}, 3000);
    a = look({}, 3100);
    CHECK(a.takes.empty() && a.make.empty() && a.remove.empty());

    // refused while it lies here: it goes, and our player gets it back
    held[0xCCEF2] = 4;
    drop.ref = 0xFF000301;
    a = look({drop}, 4000);
    CHECK(a.drops.size() == 1 && a.drops[0].seq == 2);
    items.Dropped(2, 0, 4100);
    a = look({drop}, 4500);
    CHECK((a.remove == std::vector<uint32_t>{0xFF000301} && a.refunds.size() == 1 && a.refunds[0].item == 0xCCEF2 &&
        a.refunds[0].count == 1));
    held[0xCCEF2] = 5;
    a = look({}, 5000);
    CHECK(a.takes.empty() && a.refunds.empty());

    // refused, but our player has picked it up meanwhile: nothing to give back
    held[0xCCEF2] = 4;
    drop.ref = 0xFF000302;
    look({drop}, 6000);
    items.Dropped(3, 0, 6100);
    held[0xCCEF2] = 5;
    a = look({}, 6500);
    CHECK(a.takes.empty() && a.refunds.empty() && a.remove.empty());

    // placed by the host's game but never shown (picked up there at once): ours goes in the end
    held[0xCCEF2] = 4;
    drop.ref = 0xFF000303;
    look({drop}, 7000);
    items.Dropped(4, 0xFF001400, 7100);
    a = look({drop}, 7500);
    CHECK(a.remove.empty());
    a = look({drop}, 7200 + coop::kHostItemStaleMs);
    CHECK(a.remove == std::vector<uint32_t>{0xFF000303});
}

TEST(npc_pose_round_trip_and_checks)
{
    NpcPose in;
    in.ref = 0xFF001234;
    in.bonesHash = 0xABCDEF01;
    in.x = -70974.5f; in.y = 2329.5f; in.z = 8380.0f;
    in.rootX = 1.5f; in.rootY = -2.5f; in.rootZ = 3.25f;
    in.held = in.hosts = true;
    for (int i = 0; i < 22 * 4; ++i)
        in.quats.push_back(static_cast<int16_t>(i * 300 - 13000));
    for (int i = 0; i < 22 * 7; ++i)
        in.world.push_back(static_cast<int16_t>(i * 200 - 15000));
    Bytes b = Encode(in);
    Reader r(b);
    MsgType type;
    NpcPose out;
    CHECK(r.Type(type) && type == MsgType::NpcPose && Decode(r, out));
    CHECK(out.ref == in.ref && out.bonesHash == in.bonesHash && out.rootZ == 3.25f && out.x == in.x && out.z == in.z &&
        out.quats == in.quats && out.world == in.world && out.held && !out.last && out.hosts);
    NpcPose cut = in;
    cut.world.resize(5);
    Bytes b3 = Encode(cut);
    Reader r3(b3);
    CHECK(r3.Type(type) && Decode(r3, out) && out.world.empty());
    auto refused = [&](const NpcPose& p) {
        Bytes bytes = Encode(p);
        Reader reader(bytes);
        return reader.Type(type) && !Decode(reader, out);
    };
    NpcPose bad = in;
    bad.rootX = NAN;
    CHECK(refused(bad));
    bad = in;
    bad.ref = 0x14;   // each game's own player
    CHECK(refused(bad));
}

TEST(body_poses_reach_the_host_and_the_other_friends)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] { return a.GetFriendState() == coop::FriendState::Joined &&
        b.GetFriendState() == coop::FriendState::Joined; }));
    NpcPose pose;
    pose.ref = 0x104C0C;
    pose.quats.assign(16, 100);
    pose.names.assign(4, 1);
    pose.x = 10;
    pose.last = true;
    pose.hosts = true;   // only the host's own game may say so
    a.SendNpcPose(pose);
    std::vector<NpcPose> onHost, onB, onA;
    auto collect = [&] {
        for (auto& p : host.TakeNpcPoses()) onHost.push_back(p);
        for (auto& p : a.TakeNpcPoses()) onA.push_back(p);
        for (auto& p : b.TakeNpcPoses()) onB.push_back(p);
    };
    CHECK(RunUntil({&host, &a, &b}, [&] { collect(); return !onHost.empty() && !onB.empty(); }));
    CHECK((onHost.size() == 1 && onHost[0].ref == 0x104C0C && !onHost[0].hosts && onB.size() == 1 && onB[0].x == 10 &&
        !onB[0].hosts && onA.empty()));
    pose.x = 20;
    pose.held = true;
    host.SendNpcPose(pose);
    CHECK(RunUntil({&host, &a, &b}, [&] { collect(); return !onA.empty() && onB.size() == 2; }));
    CHECK((onA.size() == 1 && onA[0].x == 20 && onA[0].hosts && onA[0].held && onHost.size() == 1));
    a.Stop();
    b.Stop();
    host.Stop();
}

TEST(friend_movables_move_both_ways_but_are_never_picked_up)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem crate{0x10B8D0, 0x1093C0, 1, true, 10, 0, 0, true};
    crate.movable = true;
    items.Heard({0x10B8D0, 0x1093C0, 1, true, 10, 0, 0});
    auto a = items.Look({crate}, true, 1000);
    CHECK(a.moved.empty() && a.move.empty() && a.takes.empty());
    crate.byMe = true;
    crate.x = 80;
    a = items.Look({crate}, true, 1500);
    CHECK(a.moved.size() == 1 && a.moved[0].ref == 0x10B8D0 && a.moved[0].x == 80);
    a = items.Look({}, true, 2000);
    CHECK(a.takes.empty());
    a = items.Look({crate}, true, 2500);
    LocalItem hidden = crate;
    hidden.present = false;
    a = items.Look({hidden}, true, 3000);
    CHECK(a.takes.empty());
    LocalItem weed{0x178A81, 0xCD5AE, 1, true, 500, 0, 0, false};
    weed.movable = true;
    items.Heard({0x178A81, 0xCD5AE, 1, true, 900, 0, 0, 0, 0, 1.0f});
    a = items.Look({weed}, true, 4000);
    CHECK(a.move.size() == 1 && a.move[0].ref == 0x178A81 && a.move[0].x == 900 && a.move[0].rz == 1.0f);

    LocalItem rolling{0x178A7E, 0xCD5AE, 1, true, 5000, 0, 0, false};
    rolling.movable = true;
    items.Heard({0x178A7E, 0xCD5AE, 1, true, 5000, 0, 0}, 5000);
    items.Look({rolling}, true, 5000);
    rolling.x = 5200;
    rolling.rz = 2.0f;
    a = items.Look({rolling}, true, 5500);
    CHECK(a.moved.empty());
    LocalItem kicked{0x178A7C, 0xCD5AE, 1, true, 50, 0, 0, true};
    kicked.movable = true;
    items.Heard({0x178A7C, 0xCD5AE, 1, true, 50, 0, 0}, 5000);
    items.Look({kicked}, true, 5000);
    kicked.x = 700;
    kicked.nearMe = false;
    kicked.byMe = true;
    a = items.Look({kicked}, true, 5500);
    CHECK(a.moved.size() == 1 && a.moved[0].ref == 0x178A7C && a.moved[0].x == 700);
}

TEST(friends_item_moves_reach_the_host_checked)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));

    host.SetWorldItems({{0x171CAA, 0x171CE0, 1, true, 100, 0, 0},
        {0x172217, 0x32EFE, 1, true, 0, 0, 50, 0, 0, 0, true}});
    coop::LocalItem can{0x171CAA, 0x171CE0, 1, true, 0, 0, 0, false};
    coop::LocalItem bottle{0x172217, 0x32EFE, 1, true, 0, 0, 50, false};
    can.byMe = bottle.byMe = true;
    CHECK(RunUntil({&host, &buddy}, [&] { return !buddy.LookAtItems({can, bottle}, true).move.empty(); }));
    can.x = 100;
    buddy.LookAtItems({can, bottle}, true);
    can.x = 300;
    bottle.x = 200;
    buddy.LookAtItems({can, bottle}, true);
    std::vector<coop::Coop::ItemMoveFrom> moves;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& m : host.TakeItemMoves())
            moves.push_back(m);
        return !moves.empty();
    }));
    RunUntil({&host, &buddy}, [&] {
        for (auto& m : host.TakeItemMoves())
            moves.push_back(m);
        return false;
    }, 200);
    CHECK((moves.size() == 1 && moves[0].playerId == buddy.MyPlayerId() && moves[0].move.ref == 0x171CAA &&
        moves[0].move.x == 300));

    can.x = 300 + 2 * coop::kMaxItemMoveReach;
    buddy.LookAtItems({can, bottle, {0x175000, 0x32EFE, 1, true, 10, 10, 10, false}}, true);
    buddy.LookAtItems({can, bottle, {0x175000, 0x32EFE, 1, true, 900, 10, 10, false}}, true);
    moves.clear();
    RunUntil({&host, &buddy}, [&] {
        for (auto& m : host.TakeItemMoves())
            moves.push_back(m);
        return false;
    }, 300);
    CHECK(moves.empty());
    buddy.Stop();
    host.Stop();
}

TEST(desyncs_are_what_lasts_past_the_fixes)
{
    using coop::DesyncKind;
    using coop::DesyncAspect;
    coop::DesyncTracker t;
    const coop::Disagreement dead{DesyncKind::Npc, 0x104C0C, DesyncAspect::Life, "dead here, alive in the host's game"};
    t.Saw(dead, 1000);
    t.Saw(dead, 3000);
    CHECK(t.Sweep(3000).empty());
    CHECK(t.Sweep(3000 + coop::kDesyncGoneMs + 1).empty() && t.Lasting().Total() == 0);

    for (uint32_t ms = 10000; ms <= 10000 + coop::kDesyncGraceMs; ms += 1000)
        t.Saw(dead, ms);
    auto events = t.Sweep(10000 + coop::kDesyncGraceMs);
    CHECK(events.size() == 1 && events[0].started && events[0].what.ref == 0x104C0C);
    CHECK(t.Lasting().npcs == 1 && t.Lasting().items == 0);
    t.Saw(dead, 16000);
    CHECK(t.Sweep(16000).empty());
    events = t.Sweep(16000 + coop::kDesyncGoneMs + 1);
    CHECK(events.size() == 1 && !events[0].started && events[0].lastedMs == 6000 && t.Lasting().Total() == 0);

    t.Saw({DesyncKind::Door, 0x1, DesyncAspect::Door, "should be open"}, 30000);
    t.Saw({DesyncKind::Item, 0x1, DesyncAspect::Place, "100 units off"}, 30000);
    t.Saw({DesyncKind::Item, 0x1, DesyncAspect::Place, "120 units off"}, 34000);
    t.Saw({DesyncKind::Item, 0x1, DesyncAspect::Place, "130 units off"}, 34000 + coop::kDesyncGoneMs + 1);
    CHECK(t.Sweep(34000 + coop::kDesyncGoneMs + 1).empty());
    for (uint32_t i = 0; i < coop::kMaxDesyncs + 10; ++i)
        t.Saw({DesyncKind::Npc, 0x1000 + i, DesyncAspect::Health, ""}, 50000);
    t.Sweep(50000);

    MsgType mt;
    DesyncReport rep;
    Bytes b = Encode(DesyncReport{2, 0, 1});
    Reader r(b);
    CHECK(r.Type(mt) && mt == MsgType::DesyncReport && Decode(r, rep) && rep.npcs == 2 && rep.doors == 1);
    Bytes said = Encode(DesyncReport{1, 0, 0, 0, 0, {"NPC 00163158 (Ranger\n, 1200 away): not here"}});
    Reader rs(said);
    CHECK(rs.Type(mt) && Decode(rs, rep) && rep.started.size() == 1 &&
        rep.started[0] == "NPC 00163158 (Ranger , 1200 away): not here");
    Bytes many = Encode(DesyncReport{static_cast<uint16_t>(kMaxDesyncCount + 1), 0, 0});
    Reader rm(many);
    CHECK(rm.Type(mt) && !Decode(rm, rep));
}

TEST(friend_items_say_what_disagrees)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem can{0x171CAA, 0x171CE0, 1, true, 100, 0, 0, false};
    items.Heard({0x171CAA, 0x171CE0, 1, true, 400, 0, 0}, 1000);
    auto a = items.Look({can}, true, 1000);
    CHECK(a.differ.size() == 1 && a.differ[0].ref == 0x171CAA && a.differ[0].aspect == coop::DesyncAspect::Place);
    can.following = true;
    a = items.Look({can}, true, 1500);
    CHECK(a.differ.empty());
    LocalItem weed{0x178A81, 0xCD5AE, 1, true, 100, 0, 0, false};
    weed.movable = true;
    items.Heard({0x178A81, 0xCD5AE, 1, true, 900, 0, 0}, 2000);
    a = items.Look({weed}, true, 2000);
    CHECK(a.differ.empty());
    items.Heard({0x171CAA, 0x171CE0, 1, false, 400, 0, 0}, 3000);
    can.following = false;
    a = items.Look({can}, true, 3000);
    CHECK(a.differ.size() == 1 && a.differ[0].aspect == coop::DesyncAspect::There);
    LocalItem bottle{0x172217, 0x32EFE, 1, false, 10, 0, 0, false};
    items.Heard({0x172217, 0x32EFE, 1, true, 10, 0, 0}, 4000);
    a = items.Look({bottle}, true, 4000);
    CHECK(a.differ.size() == 1 && a.differ[0].ref == 0x172217 && a.differ[0].detail.find("gone here") == 0);
}

TEST(quests_and_variables_are_out_of_step_only_past_their_own_time)
{
    using coop::DesyncAspect;
    using coop::DesyncKind;
    coop::DesyncTracker t;
    for (uint32_t ms = 0; ms <= 60000; ms += 5000)   // looked at every 5 s: seen that seldom is still one spell
    {
        t.Saw({DesyncKind::Quest, 0x104EAE, DesyncAspect::Stage, "stage 10 here, 20 in the host's game"}, ms);
        t.Saw({DesyncKind::Variable, 0x104EAE, DesyncAspect::Stage, "bDone 0 here, 1 in the host's game"}, ms);
        t.Saw({DesyncKind::Npc, 0x104C0C, DesyncAspect::Gear, "lacks 1"}, ms);
        t.Saw({DesyncKind::Npc, 0x104C0C, DesyncAspect::Gear, "lacks 1"}, ms + 2500);
        auto events = t.Sweep(ms + 2500);
        CHECK(events.size() == (ms == 15000 || ms == 20000 || ms == 60000 ? 1u : 0u));
        if (ms == 15000)
            CHECK(events[0].what.kind == DesyncKind::Variable && t.Lasting().Total() == 0);   // the log's only
        if (ms == 60000)
            CHECK(events[0].what.kind == DesyncKind::Quest && t.Lasting().quests == 1 && t.Lasting().npcs == 1);
    }
    CHECK(t.Sweep(80000).size() == 3 && t.Lasting().Total() == 0);
}

TEST(screens_differ_by_forced_weather_and_effects)
{
    using coop::DesyncKind;
    CHECK(coop::CompareScreens(0, {}, 0, {}).empty() && coop::CompareScreens(5, {1, 2}, 5, {2, 1}).empty());
    auto d = coop::CompareScreens(5, {1, 2}, 0, {2, 3});
    CHECK(d.size() == 3 && d[0].kind == DesyncKind::Weather && d[0].ref == 5 && d[1].ref == 1 && d[2].ref == 3);
    CHECK(coop::CompareScreens(0, {}, 7, {})[0].ref == 7);
    coop::DesyncTracker t;
    for (uint32_t ms = 0; ms <= 120000; ms += 5000)
    {
        for (const auto& one : d)
            t.Saw(one, ms);
        CHECK(t.Sweep(ms).size() == (ms == 120000 ? 3u : 0u));
    }
    CHECK(t.Lasting().weather == 1 && t.Lasting().Total() == 1);   // the effects are for the log only

    net::HostScreen said{0x000E3792, {1, 2, 3}}, heard;
    net::Bytes b = net::Encode(said);
    net::Reader r(b.data(), b.size());
    net::MsgType type;
    CHECK(r.Type(type) && type == net::MsgType::HostScreen && net::Decode(r, heard) && heard.forced == said.forced && heard.effects == said.effects);
    b.pop_back();
    net::Reader cut(b.data(), b.size());
    CHECK(cut.Type(type) && !net::Decode(cut, heard));
}

TEST(values_each_player_keeps_are_not_out_of_step)
{
    const std::vector<std::string> order{"FalloutNV.esm", "Other.esm", "honesthearts.esm"};
    CHECK(coop::IsOwnValue(0x000E7533, "CurTime", order) && !coop::IsOwnValue(0x000E7533, "bDone", order));
    CHECK(!coop::IsOwnValue(0x000E7533, "", order) && !coop::IsOwnValue(0x010E7533, "curtime", order));
    CHECK(coop::IsOwnValue(0x02008891, "fStartTimer", order) && coop::IsOwnValue(0x0017912D, "", order));
    CHECK(!coop::IsOwnValue(0x05008891, "fStartTimer", order));
    // what Black Mountain Radio played last
    CHECK(coop::IsOwnValue(0x000E61A6, "LastSongPlayed2", order) && !coop::IsOwnValue(0x000E61A6, "testvar", order));
}

TEST(a_friends_lasting_desync_reaches_the_host)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    std::vector<std::string> atHost, atBuddy;
    CHECK(RunUntil({&host, &buddy}, [&] {
        buddy.SawDesync({coop::DesyncKind::Npc, 0x104C0C, coop::DesyncAspect::Life, "dead here, alive in the host's game"});
        for (auto& n : host.TakeDesyncNotices()) atHost.push_back(n);
        for (auto& n : buddy.TakeDesyncNotices()) atBuddy.push_back(n);
        return !atHost.empty() && !atBuddy.empty();
    }, coop::kDesyncGraceMs + 3000));
    CHECK(atBuddy.size() == 1 && atBuddy[0].find("dead here") != std::string::npos);
    CHECK(atHost.size() == 1 && atHost[0].find("Buddy") != std::string::npos);
    buddy.Stop();
    host.Stop();
}

TEST(companions_are_the_partys)
{
    MsgType t;
    net::CompanionStates cs;
    Bytes b = Encode(net::CompanionStates{{{0xE32A9, 0}, {0x92BD2, 2}, {0x104C0C, net::kCompanionWaiting}}});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::CompanionStates && Decode(r, cs) && cs.companions.size() == 3 &&
        cs.companions[1].leader == 2 && cs.companions[2].leader == net::kCompanionWaiting);
    Bytes none = Encode(net::CompanionStates{});
    Reader rn(none);
    CHECK(rn.Type(t) && Decode(rn, cs) && cs.companions.empty());
    auto bad = [&](const net::CompanionStates& m) {
        Bytes x = Encode(m);
        Reader rx(x);
        return rx.Type(t) && !Decode(rx, cs);
    };
    CHECK(bad(net::CompanionStates{{{0xE32A9, 0}, {0xE32A9, 1}}}));
    CHECK(bad(net::CompanionStates{{{0xE32A9, 9}}}));
    CHECK(bad(net::CompanionStates{{{0x14, 0}}}));
    net::CompanionOrder o;
    Bytes ob = Encode(net::CompanionOrder{0xE32A9, net::CompanionOrderKind::Wait});
    Reader ro(ob);
    CHECK(ro.Type(t) && t == MsgType::CompanionOrder && Decode(ro, o) && o.order == net::CompanionOrderKind::Wait);
    ob[ob.size() - 1] = 3;
    Reader ro2(ob);
    CHECK(ro2.Type(t) && !Decode(ro2, o));

    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    host.SetCompanions({{0xE32A9, coop::kHostPlayerId}});
    uint8_t leader = 9;
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.CompanionLeader(0xE32A9, leader); }));
    CHECK(leader == coop::kHostPlayerId && !buddy.CompanionLeader(0x92BD2, leader));
    buddy.OrderCompanion(0xE32A9, net::CompanionOrderKind::FollowMe);
    buddy.OrderCompanion(0x92BD2, net::CompanionOrderKind::FollowMe);
    std::vector<coop::Coop::CompanionOrderFrom> orders;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& x : host.TakeCompanionOrders()) orders.push_back(x);
        return !orders.empty();
    }));
    RunUntil({&host, &buddy}, [&] { for (auto& x : host.TakeCompanionOrders()) orders.push_back(x); return false; }, 200);
    CHECK((orders.size() == 1 && orders[0].playerId == buddy.MyPlayerId() && orders[0].order.ref == 0xE32A9 &&
        orders[0].order.order == net::CompanionOrderKind::FollowMe));
    host.SetCompanions({{0xE32A9, buddy.MyPlayerId()}});
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.CompanionLeader(0xE32A9, leader) && leader == buddy.MyPlayerId(); }));
    buddy.Stop();
    host.Stop();
}

TEST(friends_follow_what_quest_scripts_do_to_the_host)
{
    MsgType t;
    net::PlayerCommand c;
    net::PlayerCommand take{net::PlayerCommandKind::RemoveAllTypedItems, 0, 0x01004F12, {1, 0, 40}, 0};
    Bytes b = Encode(take);
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::PlayerCommand && Decode(r, c) && c.kind == net::PlayerCommandKind::RemoveAllTypedItems &&
        c.ref == 0x01004F12 && c.n[2] == 40);
    auto bad = [&](const net::PlayerCommand& m) {
        Bytes x = Encode(m);
        Reader rx(x);
        return rx.Type(t) && !Decode(rx, c);
    };
    CHECK(bad({net::PlayerCommandKind::AddItem, 0xFF000801, 0, {1}}));
    CHECK(bad({net::PlayerCommandKind::GiveAllItems, 0, 0x14}));
    CHECK(bad({net::PlayerCommandKind::AddItem, 0x15169, 0, {net::kMaxPlayerCommandNumber + 1}}));
    net::PlayerCommand back{net::PlayerCommandKind::GiveAllTypedItems, 0x000F0F05, 0x00139B6B, {1, 1, 0},
        static_cast<uint8_t>(3 << net::kCommandArgsShift)};
    Bytes bb = Encode(back);
    Reader rb(bb);
    CHECK(rb.Type(t) && Decode(rb, c) && c.kind == net::PlayerCommandKind::GiveAllTypedItems && c.form == 0x000F0F05 &&
        c.ref == 0x00139B6B && c.n[1] == 1 && c.flags == back.flags);
    CHECK(net::IsWholeInventoryKind(c.kind) && !net::IsTakeKind(c.kind) && net::IsTakeKind(take.kind));
    CHECK(bad({net::PlayerCommandKind::GiveAllTypedItems, 0xFF000801, 0x00139B6B}));
    Bytes odd = Encode(net::PlayerCommand{net::PlayerCommandKind::AddPerk, 0x31DB7});
    odd[1] = static_cast<uint8_t>(net::PlayerCommandKind::Last) + 1;
    Reader ro(odd);
    CHECK(ro.Type(t) && !Decode(ro, c));

    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    host.SharePlayerCommand(take);
    host.SharePlayerCommand({net::PlayerCommandKind::EquipItem, 0x01004E0D, 0, {0, 1}});
    buddy.SharePlayerCommand({net::PlayerCommandKind::AddItem, 0x15169, 0, {5}});
    std::vector<net::PlayerCommand> got;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& x : buddy.TakePlayerCommands()) got.push_back(x);
        return got.size() >= 2;
    }));
    CHECK(got[0].kind == net::PlayerCommandKind::RemoveAllTypedItems && got[1].form == 0x01004E0D);
    CHECK(host.TakePlayerCommands().empty());
    std::vector<uint8_t> welcomed = host.TakeWelcomed();
    CHECK(welcomed.size() == 1 && welcomed[0] == buddy.MyPlayerId() && host.TakeWelcomed().empty());
    host.SharePlayerCommandWith(77, back);
    host.SharePlayerCommandWith(buddy.MyPlayerId(), back);
    got.clear();
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& x : buddy.TakePlayerCommands()) got.push_back(x);
        return !got.empty();
    }));
    CHECK(got.size() == 1 && got[0].kind == net::PlayerCommandKind::GiveAllTypedItems);
    buddy.Stop();
    host.Stop();
}

TEST(radios_play_the_hosts_songs)
{
    MsgType t;
    net::RadioLine l;
    std::vector<net::RadioPick> run = {{0x14DFB6, 0x14EB2F}, {0x14F114, 0x14F120}, {0x16ACEA, 0x16B812}};
    Bytes b = Encode(net::RadioLine{0x16B74C, 0x16B812, 3, 61000, 1, run});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::RadioLine && Decode(r, l) && l.station == 0x16B74C && l.info == 0x16B812 && l.seq == 3 &&
        l.elapsed == 61000 && l.part == 1 && l.run.size() == 3 && l.run[2].topic == 0x16ACEA && l.run[2].info == 0x16B812);
    auto refused = [&](const net::RadioLine& bad) {
        Bytes x = Encode(bad);
        Reader rx(x);
        return rx.Type(t) && !Decode(rx, l);
    };
    CHECK(refused(net::RadioLine{0x16B74C, 0x16B812, 3, 61000, 64, run}));
    CHECK(refused(net::RadioLine{0x16B74C, 0x16B812, 3, 3600000, 0, run}));
    CHECK(refused(net::RadioLine{0x16B74C, 0, 3, 0, 0, run}));
    CHECK(refused(net::RadioLine{0xFF000801, 0x16B812, 3, 0, 0, run}));
    CHECK(refused(net::RadioLine{0x16B74C, 0x16B812, 3, 0, 0, {{0x16ACEA, 0}}}));
    CHECK(refused(net::RadioLine{0x16B74C, 0x16B812, 3, 0, 0, {{0x16ACEA, 0xFF000900}}}));
    Bytes longRun = Encode(net::RadioLine{0x16B74C, 0x16B812, 3, 0, 0, std::vector<net::RadioPick>(40, run[0])});
    Reader rr(longRun);
    CHECK(rr.Type(t) && Decode(rr, l) && l.run.size() == net::kMaxRadioRun);
    Bytes lying = Encode(net::RadioLine{0x16B74C, 0x16B812, 3, 0, 0, {}});
    lying.back() = 200;
    Reader rly(lying);
    CHECK(rly.Type(t) && !Decode(rly, l));

    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    host.ShareRadioLine(net::RadioLine{0x16B74C, 0x16B812, 0, 0, 0, run}, 1000);
    host.ShareRadioLine(net::RadioLine{0x16B74C, 0x16B813, 0, 0, 1, run}, 2000);
    std::map<uint32_t, net::RadioLine> got;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& [s, x] : buddy.TakeRadioLines()) got[s] = x;
        return got.count(0x16B74C) && got[0x16B74C].info == 0x16B813;
    }));
    CHECK(got[0x16B74C].seq == 2);
    buddy.Stop();
    host.Stop();
}

TEST(chat_lines_are_cleaned_and_limited)
{
    using coop::CleanChat;
    CHECK(CleanChat("  hello   there  ") == "hello there");
    CHECK(CleanChat("a\tb\nc\x01" "d") == "a bcd");
    CHECK(CleanChat("<b>fish & chips</b>") == "(b)fish + chips(/b)");
    CHECK(CleanChat("caf\xE9") == "caf");
    CHECK(CleanChat("   ").empty() && CleanChat("").empty());
    CHECK(CleanChat(std::string(500, 'x')).size() == coop::kMaxChatLength);

    coop::ChatDraft d;
    using Done = coop::ChatDraft::Done;
    for (char c : std::string("hey"))
        CHECK(d.Type(static_cast<unsigned char>(c)) == Done::No);
    CHECK(d.Type('\b') == Done::No && d.Text() == "he");
    CHECK(d.Type(0x07) == Done::No && d.Type(0xE9) == Done::No && d.Text() == "he");
    CHECK(d.Type('\r') == Done::Send && d.Take() == "he" && d.Text().empty());
    d.Type('x');
    CHECK(d.Type(0x1B) == Done::Cancel && d.Text().empty());
    for (int i = 0; i < 300; ++i)
        d.Type('a');
    CHECK(d.Text().size() == coop::kMaxChatLength);
    CHECK(d.Type('\b') == Done::No && d.Text().size() == coop::kMaxChatLength - 1);

    using coop::MixSpeech;
    CHECK(MixSpeech(0, 100, 0, 0).volume == 1 && std::fabs(MixSpeech(0, 100, 0, 0).pan) < 0.01f);
    CHECK(MixSpeech(0, 5000, 0, 0).volume == 0);
    float half = (coop::kSpeechFullRange + coop::kSpeechSilentRange) / 2;
    CHECK(std::fabs(MixSpeech(0, half, 0, 0).volume - 0.5f) < 0.01f);
    CHECK(MixSpeech(300, 0, 0, 0).pan > 0.99f);
    CHECK(MixSpeech(-300, 0, 0, 0).pan < -0.99f);
    CHECK(MixSpeech(300, 0, 0, 1.5707964f).pan < 0.01f);
    CHECK(MixSpeech(0, 0, 0, 0).volume == 1 && MixSpeech(0, 0, 0, 0).pan == 0);

    coop::ChatLimiter limit;
    for (int i = 0; i < coop::kChatLinesPerWindow; ++i)
        CHECK(limit.Allow(1000 + i));
    CHECK(!limit.Allow(1100));
    CHECK(limit.Allow(1000 + coop::kChatWindowMs));
}

TEST(voice_effects_change_how_a_line_sounds)
{
    using coop::ApplyVoiceEffect;
    using coop::VoiceEffect;
    const uint32_t rate = 22050;
    auto tone = [&](float hz, size_t n) {
        std::vector<int16_t> s(n);
        for (size_t i = 0; i < n; ++i)
            s[i] = static_cast<int16_t>(10000 * std::sin(6.2831853f * hz * i / rate));
        return s;
    };
    auto loudness = [](const std::vector<int16_t>& s, size_t from, size_t to) {
        double sum = 0;
        for (size_t i = from; i < to && i < s.size(); ++i)
            sum += std::fabs(static_cast<double>(s[i]));
        return sum / static_cast<double>(to - from);
    };
    std::vector<int16_t> line = tone(1000, rate / 2);
    std::vector<int16_t> same = line;
    ApplyVoiceEffect(same, rate, VoiceEffect::None);
    CHECK(same == line);
    std::vector<int16_t> echo = line;
    ApplyVoiceEffect(echo, rate, VoiceEffect::Echo);
    CHECK(echo.size() > line.size() && loudness(echo, line.size(), echo.size()) > 100);
    std::vector<int16_t> hum = tone(60, rate / 2), mid = tone(1000, rate / 2);
    ApplyVoiceEffect(hum, rate, VoiceEffect::Radio);
    ApplyVoiceEffect(mid, rate, VoiceEffect::Radio);
    CHECK(loudness(hum, 2000, hum.size()) < loudness(mid, 2000, mid.size()) / 3);
    std::vector<int16_t> robot = line, megaphone = line, none;
    ApplyVoiceEffect(robot, rate, VoiceEffect::Robot);
    ApplyVoiceEffect(megaphone, rate, VoiceEffect::Megaphone);
    ApplyVoiceEffect(none, rate, VoiceEffect::Echo);
    CHECK(robot != line && megaphone != line && none.empty() && robot.size() == line.size());

    coop::VoiceStyle style;
    CHECK(style.Valid());
    style.effect = static_cast<uint8_t>(VoiceEffect::Count);
    CHECK(!style.Valid());
}

TEST(voices_are_mixed_from_where_players_are)
{
    using namespace coop;
    VoiceMixer mixer;
    std::vector<int16_t> voice(kVoiceRate / 10, 8000);
    std::vector<int16_t> out(2 * 240);
    mixer.Push(1, voice.data(), kVoiceStartSamples / 2);
    mixer.SetMix(1, 1, 0);
    mixer.Mix(out.data(), 240);
    CHECK(out[0] == 0 && out[479] == 0 && mixer.Talking(1));
    mixer.Push(1, voice.data(), voice.size());
    mixer.Mix(out.data(), 240);
    mixer.Mix(out.data(), 240);
    CHECK(out[478] > 4000 && out[479] > 4000);
    CHECK(mixer.Level(1) > 7000 && coop::MouthOpening(mixer.Level(1)) == 1);
    CHECK(coop::MouthOpening(0) == 0 && coop::MouthOpening(300) == 0);
    CHECK(coop::MouthOpening(2100) > 0.4f && coop::MouthOpening(2100) < 0.6f);
    mixer.SetMix(1, 1, 1);
    mixer.Mix(out.data(), 240);
    mixer.Mix(out.data(), 240);
    CHECK(std::abs(out[478]) < 100 && out[479] > 6000);
    mixer.SetMix(1, 0, 0);
    mixer.Mix(out.data(), 240);
    mixer.Mix(out.data(), 240);
    CHECK(std::abs(out[478]) < 50 && std::abs(out[479]) < 50);
    for (int i = 0; i < 20; ++i)
        mixer.Mix(out.data(), 240);
    CHECK(!mixer.Talking(1) && mixer.Level(1) == 0);
    std::vector<int16_t> lots(kVoiceRate * 2, 100);
    mixer.Push(2, lots.data(), lots.size());
    CHECK(mixer.Talking(2));
    mixer.SetMix(2, 1, 0);
    size_t played = 0;
    for (int i = 0; i < 100 && mixer.Talking(2); ++i, played += 240)
        mixer.Mix(out.data(), 240);
    CHECK(played <= kVoiceMaxSamples + 240);

    VoiceLimiter limit;
    int allowed = 0;
    for (int i = 0; i < 200; ++i)
        allowed += limit.Allow(5000, 100) ? 1 : 0;
    CHECK(allowed == static_cast<int>(VoiceLimiter::kPacketsPerSecond));
    CHECK(limit.Allow(6000, 100));
}

TEST(voice_goes_to_everyone_through_the_host)
{
    MsgType t;
    net::VoiceData m;
    Bytes b = Encode(net::VoiceData{3, {1, 2, 3}});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::VoiceData && Decode(r, m) && m.player == 3 && m.data == Bytes({1, 2, 3}));
    Bytes none = Encode(net::VoiceData{3, {}});
    Reader rn(none);
    CHECK(rn.Type(t) && !Decode(rn, m));
    Bytes lying = Encode(net::VoiceData{3, {1, 2, 3}});
    lying[2] = 0x10;
    Reader rl(lying);
    CHECK(rl.Type(t) && !Decode(rl, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    a.SendVoice(Bytes(300, 7));
    std::vector<coop::Coop::VoiceHeard> atHost, atBob, atAnn;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (auto& x : host.TakeVoice()) atHost.push_back(x);
        for (auto& x : b2.TakeVoice()) atBob.push_back(x);
        for (auto& x : a.TakeVoice()) atAnn.push_back(x);
        return !atHost.empty() && !atBob.empty();
    }));
    CHECK(atHost[0].data.size() == 300 && atBob[0].data == atHost[0].data && atBob[0].player == atHost[0].player);
    CHECK(atAnn.empty());
    b2.Stop();
    a.Stop();
    host.Stop();
}

TEST(the_mode_switches_are_sent_to_friends_and_changes_reach_them)
{
    using namespace coop;
    SaveMode balanced{GameMode::Balanced, true};
    CHECK(SaveModeButtons() == (std::vector<std::string>{"Neither", "Co-op balanced", "Friendly fire", "Both"}));
    CHECK(SaveModeFromButton(0) == ModeFromSwitches(false, false));
    CHECK(SaveModeFromButton(1) == (SaveMode{GameMode::Balanced, false}));
    CHECK(SaveModeFromButton(2) == (SaveMode{GameMode::Normal, true}));
    CHECK(SaveModeFromButton(3) == balanced);
    CHECK(SaveModeFromButton(4).mode == GameMode::Unset && SaveModeFromButton(-1).mode == GameMode::Unset);
    CHECK(Describe(balanced) == "Co-op balanced on, friendly fire on");
    CHECK(Describe(ModeFromSwitches(false, false)) == "Co-op balanced off, friendly fire off");

    Coop host, a, b2;
    host.SetSessionMode(balanced);
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == FriendState::Joined && b2.GetFriendState() == FriendState::Joined;
    }));
    CHECK(a.SessionMode() == balanced);
    a.SetSessionMode(SaveMode{});
    CHECK(a.SessionMode() == balanced);
    uint8_t bob = b2.MyPlayerId(), hostId = host.MyPlayerId();
    a.ReportPlayerHit(bob, 25);
    a.ReportPlayerHit(hostId, 10);
    float bobTook = 0, hostTook = 0;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        bobTook += b2.TakeDamage();
        hostTook += host.TakeDamage();
        return bobTook > 0 && hostTook > 0;
    }));
    CHECK(bobTook == 25 && hostTook == 10);
    SaveMode plain = ModeFromSwitches(false, false);
    host.SetSessionMode(plain);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return a.SessionMode() == plain && b2.SessionMode() == plain; }));
    b2.Stop();
    a.Stop();
    host.Stop();

    Coop host2, c;
    host2.SetSessionMode(SaveMode{GameMode::Normal, false});
    CHECK(host2.Host(kTestPort, "Host"));
    CHECK(c.Join("127.0.0.1", kTestPort, "Cat"));
    CHECK(RunUntil({&host2, &c}, [&] { return c.GetFriendState() == FriendState::Joined; }));
    c.ReportPlayerHit(host2.MyPlayerId(), 50);
    float took = 0;
    RunUntil({&host2, &c}, [&] { took += host2.TakeDamage(); return false; }, 500);
    CHECK(took == 0);
    c.Stop();
    host2.Stop();
}

TEST(co_op_balanced_numbers)
{
    const coop::Balance& b = coop::CoopBalance();
    for (int endurance = 1; endurance <= 10; ++endurance)
    {
        float game = 100.0f + endurance * 20, jsawyer = 50.0f + endurance * 10;
        CHECK(std::fabs(game / b.damageToPlayers - jsawyer) < 0.01f);
    }
    CHECK(b.damageByPlayers > 1);
    for (const coop::HealEffect& e : coop::kHealEffects)
    {
        CHECK((e.seconds == 0) == (e.gameSeconds == 0));
        if (e.seconds == 0)
            CHECK(e.health * 3 == e.gameHealth * 2);
        else
            CHECK(e.health * e.seconds < e.gameHealth * e.gameSeconds);
    }
    CHECK(coop::kHealEffects[0].health == 4 && coop::kHealEffects[0].seconds == 5);
    CHECK(coop::kHealEffects[1].health == 5 && coop::kHealEffects[1].seconds == 5);
    CHECK(coop::kHealEffects[2].health == 20 && coop::kHealEffects[3].health == 24);
    CHECK(coop::DamageTaken(10, true) == 20 && coop::DamageTaken(10, false) == 10);
    CHECK(std::fabs(2 * b.headshotMult - 3) < 0.01f && b.limbMult < 1);
}

TEST(items_keep_their_condition_and_weapon_mods)
{
    using net::ItemCount;
    const uint32_t gun = 0x000E3778, ammo = 0x0004241C;
    std::vector<ItemCount> host = {{gun, 1, 47, 3}, {gun, 1, 100, 0}, {ammo, 30}};
    std::vector<ItemCount> ours = {{gun, 2, 100, 0}, {ammo, 30}};
    std::vector<ItemCount> fix = coop::ItemDiff(ours, host);
    CHECK(fix.size() == 2);
    bool removedNew = false, addedWorn = false;
    for (const ItemCount& f : fix)
    {
        removedNew |= f.item == gun && f.health == 100 && f.mods == 0 && f.count == -1;
        addedWorn |= f.item == gun && f.health == 47 && f.mods == 3 && f.count == 1;
    }
    CHECK(removedNew && addedWorn);
    CHECK(coop::ItemDiff(host, host).empty());

    MsgType t;
    net::ContainerContents m;
    Bytes b = Encode(net::ContainerContents{0x00104C10, 3, host});
    Reader r(b);
    CHECK(r.Type(t) && Decode(r, m) && m.items == host);
    auto refused = [&](std::vector<ItemCount> items) {
        Bytes x = Encode(net::ContainerContents{0x00104C10, 3, items});
        Reader rx(x);
        return rx.Type(t) && !Decode(rx, m);
    };
    CHECK(refused({{gun, 1, 150, 0}}));
    CHECK(refused({{gun, 1, 50, 9}}));
    CHECK(refused({{gun, 1, 47, 3}, {gun, 2, 47, 3}}));
    CHECK(!refused({{gun, 1, 47, 3}, {gun, 2, 47, 1}}));
}

TEST(ping_round_trips_and_rejects_bad_values)
{
    MsgType t;
    net::Ping good;
    good.player = 2;
    good.space = 0xDA726;
    good.x = 100.5f;
    good.y = -200.25f;
    good.z = 300;
    good.name = "Marked spot";
    Bytes b = Encode(good);
    net::Ping m;
    {
        Reader r(b);
        CHECK(r.Type(t) && t == MsgType::Ping && Decode(r, m));
        CHECK(m.player == 2 && m.kind == net::PingKind::Spot && m.target == 0 && m.space == 0xDA726 && m.x == 100.5f &&
            m.y == -200.25f && m.z == 300 && m.name == "Marked spot");
    }
    auto rejected = [&](net::Ping bad) {
        Bytes x = Encode(bad);
        Reader r(x);
        net::Ping out;
        return r.Type(t) && !Decode(r, out);
    };
    net::Ping bad = good;
    bad.space = 0;
    CHECK(rejected(bad));
    bad = good;
    bad.name.clear();
    CHECK(rejected(bad));
    bad = good;
    bad.target = 0x1234;
    CHECK(rejected(bad));
    bad = good;
    bad.kind = net::PingKind::Count;
    CHECK(rejected(bad));
    bad = good;
    bad.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(rejected(bad));
    bad = good;
    bad.z = std::numeric_limits<float>::infinity();
    CHECK(rejected(bad));
    Bytes extra = b;
    extra.push_back(0);
    {
        Reader r(extra);
        CHECK(r.Type(t) && !Decode(r, m));
    }
    Bytes shorter(b.begin(), b.end() - 1);
    {
        Reader r(shorter);
        CHECK(r.Type(t) && !Decode(r, m));
    }
    net::Ping longName = good;
    longName.name = std::string(200, 'x');
    Bytes trimmed = Encode(longName);
    Reader r(trimmed);
    CHECK(r.Type(t) && Decode(r, m) && m.name.size() == net::kMaxPingName);
}

TEST(a_ping_says_what_kind_of_thing_it_marks)
{
    using coop::ClassifyPing;
    using coop::PingThing;
    using net::PingKind;
    auto is = [](const coop::PingLook& look, PingKind kind, const std::string& name) { return look.kind == kind && look.name == name; };
    CHECK(is(ClassifyPing(PingThing::Nothing, ""), PingKind::Spot, "Over here"));
    CHECK(is(ClassifyPing(PingThing::Scenery, "Rock"), PingKind::Spot, "Marked spot"));
    CHECK(is(ClassifyPing(PingThing::Actor, "Raider"), PingKind::Spot, "Marked spot"));
    CHECK(is(ClassifyPing(PingThing::Loot, "Ammo Box"), PingKind::Loot, "Ammo Box"));
    CHECK(is(ClassifyPing(PingThing::Loot, ""), PingKind::Loot, "Loot"));
    CHECK(is(ClassifyPing(PingThing::Door, "Door"), PingKind::Spot, "Door"));
    CHECK(is(ClassifyPing(PingThing::Door, ""), PingKind::Spot, "Marked spot"));
    CHECK(is(ClassifyPing(PingThing::Device, "Workbench"), PingKind::Utility, "Workbench"));
    CHECK(is(ClassifyPing(PingThing::Device, "Reloading Bench"), PingKind::Utility, "Reloading Bench"));
    CHECK(is(ClassifyPing(PingThing::Device, "Campfire"), PingKind::Utility, "Campfire"));
    CHECK(is(ClassifyPing(PingThing::Device, "Magazine Vending Machine"), PingKind::Utility, "Magazine Vending Machine"));
    CHECK(is(ClassifyPing(PingThing::Device, "Radio"), PingKind::Spot, "Radio"));
    CHECK(is(ClassifyPing(PingThing::Device, ""), PingKind::Spot, "Marked spot"));
    CHECK(ClassifyPing(PingThing::Loot, std::string(200, 'x')).name.size() == coop::kMaxPingThingName);

    for (PingKind kind : {PingKind::Spot, PingKind::Loot, PingKind::Utility, PingKind::Enemy, PingKind::Person, PingKind::Friend})
    {
        net::Ping sent;
        sent.kind = kind;
        sent.space = 7;
        sent.name = "Workbench";
        Bytes b = Encode(sent);
        Reader r(b);
        MsgType t;
        net::Ping got;
        CHECK(r.Type(t) && Decode(r, got) && got.kind == kind);
    }
    coop::PingBoard board;
    board.Add(1, "Ann", "Ammo Box", 0, 0, 0, 1000, static_cast<uint8_t>(PingKind::Loot));
    CHECK(board.Slots()[0].kind == static_cast<uint8_t>(PingKind::Loot));
}

TEST(a_character_ping_says_who_and_follows_the_host_ref)
{
    using coop::ClassifyCharacterPing;
    using coop::PingCharacter;
    using net::PingKind;
    auto aim = [](std::string name, int player, uint32_t hostRef, bool dead, bool hostile) {
        PingCharacter c;
        c.name = name;
        c.player = player;
        c.hostRef = hostRef;
        c.dead = dead;
        c.hostile = hostile;
        return ClassifyCharacterPing(c);
    };
    coop::PingAim a = aim("Powder Ganger", -1, 0x0010ABCD, false, true);
    CHECK(a.kind == PingKind::Enemy && a.name == "Powder Ganger" && a.target == 0x0010ABCD);
    a = aim("Sunny Smiles", -1, 0x0010BEEF, false, false);
    CHECK(a.kind == PingKind::Person && a.name == "Sunny Smiles" && a.target == 0x0010BEEF);
    a = aim("Powder Ganger", -1, 0x0010ABCD, true, true);
    CHECK(a.kind == PingKind::Loot && a.name == "Powder Ganger (dead)" && a.target == 0x0010ABCD);
    a = aim("", -1, 0x5, true, false);
    CHECK(a.kind == PingKind::Loot && a.name == "Body");
    a = aim("", -1, 0x5, false, true);
    CHECK(a.kind == PingKind::Enemy && a.name == "Enemy");
    a = aim("", -1, 0x5, false, false);
    CHECK(a.kind == PingKind::Person && a.name == "Someone");
    a = aim("Ann", 0, 0x00000014, true, true);
    CHECK(a.kind == PingKind::Friend && a.name == "Ann" && a.target == 0);
    a = aim("Bob", 3, 0, false, false);
    CHECK(a.kind == PingKind::Friend && a.target == 3);
    a = aim("Raider", -1, 0, false, true);
    CHECK(a.kind == PingKind::Enemy && a.target == 0);
    CHECK(aim(std::string(200, 'x'), -1, 1, true, false).name.size() == coop::kMaxPingThingName);

    MsgType t;
    for (PingKind kind : {PingKind::Enemy, PingKind::Person, PingKind::Loot, PingKind::Friend})
    {
        net::Ping sent;
        sent.kind = kind;
        sent.space = 7;
        sent.target = kind == PingKind::Friend ? 3 : 0x0010ABCD;
        sent.name = "Powder Ganger";
        Bytes b = Encode(sent);
        Reader r(b);
        net::Ping got;
        CHECK(r.Type(t) && Decode(r, got) && got.kind == kind && got.target == sent.target);
    }
    net::Ping badFriend;
    badFriend.kind = PingKind::Friend;
    badFriend.space = 7;
    badFriend.target = 256;
    badFriend.name = "Ann";
    Bytes b = Encode(badFriend);
    Reader r(b);
    net::Ping got;
    CHECK(r.Type(t) && !Decode(r, got));

    coop::PingBoard board;
    board.Add(1, "Ann", "Powder Ganger", 10, 20, 30, 1000, static_cast<uint8_t>(PingKind::Enemy), 0x0010ABCD);
    CHECK(board.Slots()[0].target == 0x0010ABCD);
    board.Follow(0, 110, 220, 330);
    CHECK(board.Slots()[0].x == 110 && board.Slots()[0].y == 220 && board.Slots()[0].z == 330);
    CHECK(board.Slots()[0].until == 1000 + coop::kPingLifeMs);
}

TEST(a_loot_ping_follows_the_item_on_every_screen)
{
    using net::PingKind;
    CHECK(coop::PingItemTarget(PingKind::Loot, 0x172217) == 0x172217);
    CHECK(coop::PingItemTarget(PingKind::Utility, 0x172217) == 0);
    CHECK(coop::PingItemTarget(PingKind::Spot, 0x172217) == 0);
    CHECK(coop::PingItemTarget(PingKind::Loot, 0) == 0);

    coop::FriendItems items;
    CHECK(items.OurRefOf(0x172217) == 0x172217 && items.HostRefOf(0x172217) == 0x172217);
    CHECK(items.OurRefOf(0xFF00131C) == 0);
    items.Heard({0xFF00131C, 0x15169, 2, true, 100, 0, 0});
    items.Look({});
    CHECK(items.OurRefOf(0xFF00131C) == 0);
    items.Made(0xFF00131C, 0xFF000200);
    CHECK(items.OurRefOf(0xFF00131C) == 0xFF000200);
    CHECK(items.HostRefOf(0xFF000200) == 0xFF00131C);
    CHECK(items.HostRefOf(0xFF000999) == 0 && items.HostRefOf(0) == 0);
}

TEST(ping_gate_allows_one_a_second)
{
    coop::PingGate gate(coop::kPingSendGapMs);
    CHECK(gate.Allow(5000));
    CHECK(!gate.Allow(5000));
    CHECK(!gate.Allow(5999));
    CHECK(gate.Allow(6000));
    coop::PingGate wrap(coop::kPingSendGapMs);
    CHECK(wrap.Allow(0xFFFFFF00u));
    CHECK(!wrap.Allow(0x00000010u));
    CHECK(wrap.Allow(0x00000400u));
    coop::PingGate atZero(coop::kPingSendGapMs);
    CHECK(atZero.Allow(0));
    CHECK(!atZero.Allow(10));
}

TEST(a_new_ping_replaces_the_old_and_expires_after_15_seconds)
{
    auto used = [](const coop::PingBoard& board) {
        int n = 0;
        for (const coop::ActivePing& p : board.Slots())
            n += p.used ? 1 : 0;
        return n;
    };
    coop::PingBoard board;
    board.Add(1, "Ann", "Marked spot", 1, 2, 3, 1000);
    CHECK(used(board) == 1);
    board.Add(1, "Ann", "Over here", 4, 5, 6, 2000);
    CHECK(used(board) == 1 && board.Slots()[0].name == "Over here" && board.Slots()[0].x == 4);
    board.Add(2, "Bob", "Marked spot", 7, 8, 9, 3000);
    CHECK(used(board) == 2);
    board.Expire(2000 + coop::kPingLifeMs - 1);
    CHECK(used(board) == 2);
    board.Expire(2000 + coop::kPingLifeMs);
    CHECK(used(board) == 1 && !board.Slots()[0].used && board.Slots()[1].player == 2);
    coop::PingBoard wrap;
    wrap.Add(3, "Cat", "Marked spot", 0, 0, 0, 0xFFFFFFF0u);
    wrap.Expire(0x00000010u);
    CHECK(used(wrap) == 1);
    wrap.Expire(0xFFFFFFF0u + coop::kPingLifeMs);
    CHECK(used(wrap) == 0);
    coop::PingBoard full;
    for (uint8_t id = 0; id < coop::kPingSlots; ++id)
        full.Add(id, "P", "Marked spot", 0, 0, 0, 1000u + id);
    full.Add(9, "New", "Marked spot", 0, 0, 0, 2000);
    CHECK(used(full) == coop::kPingSlots && full.Slots()[0].player == 9);
}

TEST(a_leaving_player_loses_their_ping)
{
    coop::PingBoard board;
    board.Add(1, "Ann", "Marked spot", 0, 0, 0, 1000);
    board.Add(2, "Bob", "Marked spot", 0, 0, 0, 1000);
    board.Remove(1);
    CHECK(!board.Slots()[0].used && board.Slots()[1].used);
    board.Clear();
    CHECK(!board.Slots()[1].used);
}

TEST(a_ping_only_reaches_players_near_the_sender)
{
    coop::Pose me, sender;
    me.space = sender.space = 0xDA726;
    me.x = 1000;
    me.y = 1000;
    me.z = 100;
    sender = me;
    sender.x += 7999;
    CHECK(coop::PingInRange(&me, &sender, 8000));
    sender.x = me.x + 8000;
    CHECK(coop::PingInRange(&me, &sender, 8000));
    sender.x = me.x + 8001;
    CHECK(!coop::PingInRange(&me, &sender, 8000));
    sender.x = me.x;
    sender.z = me.z + 8001;
    CHECK(!coop::PingInRange(&me, &sender, 8000));
    sender.z = me.z;
    sender.x = me.x + 1000000;
    CHECK(coop::PingInRange(&me, &sender, 0));
    sender.space = 0x1234;
    sender.x = me.x;
    CHECK(!coop::PingInRange(&me, &sender, 8000));
    CHECK(!coop::PingInRange(&me, &sender, 0));
    sender.space = me.space;
    CHECK(!coop::PingInRange(&me, nullptr, 8000));
    CHECK(!coop::PingInRange(&me, nullptr, 0));
    CHECK(!coop::PingInRange(nullptr, &sender, 0));
}

TEST(ping_line_gives_name_and_distance)
{
    using coop::PingLine;
    CHECK(PingLine("Zyr", "Marked spot", 0, 1610) == "Zyr: Marked spot (23 m)");
    CHECK(PingLine("Zyr", "Marked spot", 0, -1610) == "Zyr: Marked spot (23 m)");
    CHECK(PingLine("Zyr", "Ammo Box", 420, 560) == "Zyr: Ammo Box (10 m)");
    CHECK(PingLine("You", "Over here", 0, 0) == "You: Over here (0 m)");
    CHECK(PingLine("<b>Zyr", "Over here", 0, 0)[0] == '(');
    CHECK(PingLine("{Zyr", "Over here", 0, 0)[0] == '(');
}

TEST(ping_labels_stay_on_screen)
{
    coop::PingLabelSpot middle = coop::PlacePingLabel(0.5f, 0.5f);
    CHECK(middle.x == 0.5f && middle.y == 0.5f);
    coop::PingLabelSpot right = coop::PlacePingLabel(1.0f, 0.5f);
    CHECK(right.x < 1.0f && right.x > 0.5f);
    coop::PingLabelSpot left = coop::PlacePingLabel(0.0f, 0.5f);
    CHECK(left.x > 0 && left.x < 0.5f);
    coop::PingLabelSpot huge = coop::PlacePingLabel(42332.75f, -9000.0f);
    CHECK(huge.x == right.x && huge.y > 0 && huge.y < 0.5f);
    CHECK(coop::PlacePingLabel(0.5f, 2.0f).y < 1.0f);
}

TEST(ping_icons_stay_on_their_spots_unless_they_would_overlap)
{
    std::array<coop::PingLabelSpot, coop::kPingSlots> spots;
    std::array<bool, coop::kPingSlots> shown = {};
    spots[0] = {0.5f, 0.5f};
    spots[1] = {0.9f, 0.5f};
    spots[2] = {0.5f, 0.5f};
    spots[3] = {0.5f, 0.5f};
    shown[0] = shown[1] = true;
    coop::SpreadPingLabels(spots, shown);
    CHECK(spots[0].y == 0.5f && spots[1].y == 0.5f);
    shown[2] = shown[3] = true;
    coop::SpreadPingLabels(spots, shown);
    CHECK(spots[0].y == 0.5f && spots[2].y < 0.5f && spots[3].y < spots[2].y);
}

TEST(ping_goes_to_everyone_through_the_host)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    net::Ping ping;
    ping.player = 200;
    ping.space = 0xDA726;
    ping.x = 10;
    ping.y = 20;
    ping.z = 30;
    ping.name = "Marked <spot>";
    a.SendPing(ping);
    ping.x = 99;
    a.SendPing(ping);
    std::vector<coop::Coop::PingHeard> atHost, atBob, atAnn;
    auto drain = [&] {
        for (auto& x : host.TakePings()) atHost.push_back(x);
        for (auto& x : b.TakePings()) atBob.push_back(x);
        for (auto& x : a.TakePings()) atAnn.push_back(x);
    };
    CHECK(RunUntil({&host, &a, &b}, [&] {
        drain();
        return !atHost.empty() && !atBob.empty();
    }));
    CHECK(atHost.size() == 1 && atHost[0].who == "Ann" && atHost[0].ping.player == a.MyPlayerId() && atHost[0].ping.x == 10);
    CHECK(atBob.size() == 1 && atBob[0].who == "Ann" && atBob[0].ping.player == a.MyPlayerId() &&
        atBob[0].ping.name == coop::CleanChat("Marked <spot>"));
    CHECK(atAnn.empty());

    atBob.clear();
    ping.x = 50;
    host.SendPing(ping);
    CHECK(RunUntil({&host, &a, &b}, [&] {
        drain();
        return !atBob.empty() && !atAnn.empty();
    }));
    CHECK(atBob[0].ping.player == host.MyPlayerId() && atBob[0].who == "Host" && atAnn[0].ping.x == 50);
    CHECK(atHost.size() == 1);
}

TEST(chat_goes_to_everyone_through_the_host)
{
    MsgType t;
    net::ChatLine m;
    coop::VoiceStyle hers{1, 2, -4, 3, static_cast<uint8_t>(coop::VoiceEffect::Robot)};
    Bytes b = Encode(net::ChatLine{2, "hi", hers});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::ChatLine && Decode(r, m) && m.player == 2 && m.text == "hi" && m.style.voice == 1 &&
        m.style.variant == 2 && m.style.pitch == -4 && m.style.speed == 3 && m.style.effect == hers.effect);
    Bytes empty = Encode(net::ChatLine{2, ""});
    Reader re(empty);
    CHECK(re.Type(t) && !Decode(re, m));
    for (coop::VoiceStyle odd : {coop::VoiceStyle{7}, coop::VoiceStyle{0, 9}, coop::VoiceStyle{0, 0, 90},
             coop::VoiceStyle{0, 0, 0, -50}, coop::VoiceStyle{0, 0, 0, 0, 200}})
    {
        Bytes x = Encode(net::ChatLine{2, "hi", odd});
        Reader rx(x);
        CHECK(rx.Type(t) && !Decode(rx, m));
    }

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    a.SendChat("  hello <all>  ", coop::VoiceStyle{1, 0, 3});
    std::vector<coop::Coop::ChatHeard> atHost, atBob, atAnn;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (auto& x : host.TakeChat()) atHost.push_back(x);
        for (auto& x : b2.TakeChat()) atBob.push_back(x);
        for (auto& x : a.TakeChat()) atAnn.push_back(x);
        return !atHost.empty() && !atBob.empty();
    }));
    CHECK(atHost[0].name == "Ann" && atHost[0].text == "hello (all)");
    CHECK(atBob[0].name == "Ann" && atBob[0].text == "hello (all)" && atBob[0].player == atHost[0].player);
    CHECK(atHost[0].style.voice == 1 && atHost[0].style.pitch == 3 && atBob[0].style.voice == 1 &&
        atBob[0].style.pitch == 3);
    host.SendChat("welcome");
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (auto& x : a.TakeChat()) atAnn.push_back(x);
        return !atAnn.empty();
    }));
    CHECK(atAnn.size() == 1 && atAnn[0].name == "Host" && atAnn[0].text == "welcome");
    for (int i = 0; i < 20; ++i)
        b2.SendChat("spam");
    size_t heard = 0;
    RunUntil({&host, &a, &b2}, [&] { heard += host.TakeChat().size(); return false; }, 1500);
    CHECK(heard == static_cast<size_t>(coop::kChatLinesPerWindow));
    b2.Stop();
    a.Stop();
    host.Stop();
}

TEST(friend_items_drops_with_reused_ids_are_still_sent)
{
    using coop::LocalItem;
    coop::FriendItems items;
    items.Look({});

    LocalItem first{0xFF000300, 0x4240, 5, true, 7, 8, 9, true};
    auto a = items.Look({first});
    CHECK(a.drops.size() == 1);
    LocalItem gone = first;
    gone.present = false;
    items.Look({gone});
    LocalItem second{0xFF000300, 0x15169, 1, true, 7, 8, 9, true};
    a = items.Look({second});
    CHECK((a.drops.size() == 1 && a.drops[0].base == 0x15169));

    items.Heard({0xFF00131C, 0x15169, 1, true, 100, 0, 0});
    items.Look({});
    items.Made(0xFF00131C, 0xFF000400);
    LocalItem copy{0xFF000400, 0x15169, 1, true, 100, 0, 0, true};
    items.Look({copy});
    a = items.Look({});
    CHECK(a.takes.size() == 1);
    LocalItem reused{0xFF000400, 0x4240, 20, true, 5, 5, 5, true};
    a = items.Look({reused});
    CHECK((a.drops.size() == 1 && a.drops[0].base == 0x4240 && a.drops[0].count == 20));
    items.Heard({0xFF00131C, 0x15169, 1, false, 100, 0, 0});
    a = items.Look({});
    CHECK(a.remove.empty());
}

TEST(quest_messages_round_trip_and_checks)
{
    auto decodes = [](const QuestStates& in, QuestStates& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::QuestStates && Decode(r, out);
    };
    QuestState vcg02{0x10A214, 0x20, 5, {5}, {{3, 3}, {5, 1}, {10, 0}}};
    QuestState vmq01{0x842DD, 0x21, 10, {10}, {{10, 1}, {25, 1}}};
    QuestStates out;
    CHECK((decodes(QuestStates{{vcg02, vmq01}}, out) && out.quests.size() == 2 && out.quests[0] == vcg02 &&
        out.quests[1] == vmq01));
    CHECK(!decodes(QuestStates{}, out));
    for (int i = 0; i < 3; ++i)
    {
        QuestStates m{{vcg02, vmq01}};
        if (i == 0) m.quests[1].quest = m.quests[0].quest;
        if (i == 1) m.quests[1].quest = 0;
        if (i == 2) m.quests[1].objectives[0].status = 4;
        CHECK(!decodes(m, out));
    }
    QuestStates many;
    for (uint32_t i = 0; i < kMaxQuestsPerMessage + 3; ++i)
        many.quests.push_back({0x1000 + i, 0x21, 0, {}, {}});
    CHECK(decodes(many, out) && out.quests.size() == kMaxQuestsPerMessage);
}

TEST(script_variables_and_line_answers_round_trip_and_check)
{
    auto type = [](const Bytes& b, MsgType want, auto& out) {
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == want && Decode(r, out);
    };
    ScriptVars vars;
    CHECK(type(Encode(ScriptVars{}), MsgType::ScriptVars, vars) && vars.vars.empty());   // a friend asks for all
    ScriptVar number{0x80664, 25, 0x4008000000000000ull}, ref{0x104A39, 1, 0xFEDCBA98ull};
    CHECK((type(Encode(ScriptVars{{number, ref}}), MsgType::ScriptVars, vars) && vars.vars.size() == 2 &&
        vars.vars[0] == number && vars.vars[1] == ref));
    CHECK(!type(Encode(ScriptVars{{{0, 1, 5}}}), MsgType::ScriptVars, vars));
    LineAnswer answer;
    CHECK(type(Encode(LineAnswer{7}), MsgType::LineAnswer, answer) && answer.seq == 7);
    CHECK(!type(Encode(LineAnswer{0}), MsgType::LineAnswer, answer));

    PartyItems held, bear{2, {{0x104A2D, 1}, {0x15169, 40}}, {0x1000, 0x2000}};
    CHECK(type(Encode(bear), MsgType::PartyItems, held) && held == bear);
    CHECK(type(Encode(PartyItems{}), MsgType::PartyItems, held) && held == PartyItems{});
    CHECK(!type(Encode(PartyItems{1, {{0xFF000123, 1}}, {}}), MsgType::PartyItems, held));
    CHECK(!type(Encode(PartyItems{1, {{0x104A2D, -1}}, {}}), MsgType::PartyItems, held));
    CHECK(!type(Encode(PartyItems{1, {}, {0}}), MsgType::PartyItems, held));

    PlayerCommand said;
    said.kind = PlayerCommandKind::LineSaid;
    said.form = 0x105186;
    PlayerCommand got;
    CHECK(type(Encode(said), MsgType::PlayerCommand, got) && got.kind == PlayerCommandKind::LineSaid &&
        got.form == 0x105186);
}

TEST(a_friends_conversation_waits_for_the_answer_to_its_last_line)
{
    coop::LineAnswers wait;
    bool late = true;
    CHECK(!wait.Waiting(1000, late) && !late);
    uint16_t begin = wait.Sent(1000), end = wait.Sent(1100);
    CHECK(begin && end && begin != end);
    CHECK(wait.Waiting(1150, late) && !late);
    wait.Answered(begin);
    CHECK(wait.Waiting(1200, late));   // the start's answer isn't the end's
    wait.Answered(end);
    CHECK(!wait.Waiting(1201, late) && !late);

    wait.Sent(5000);
    CHECK(wait.Waiting(5000 + coop::LineAnswers::kMostMs - 1, late) && !late);
    CHECK(!wait.Waiting(5000 + coop::LineAnswers::kMostMs, late) && late);
    CHECK(!wait.Waiting(5000 + coop::LineAnswers::kMostMs + 1, late) && !late);   // said once
    wait.Sent(0xFFFFFFF0u);
    CHECK(wait.Waiting(0x10, late) && !late);   // the clock starts over
    wait.Forget();
    CHECK(!wait.Waiting(0x11, late) && !late);
    for (int i = 0; i < 70000; ++i)
        CHECK(wait.Sent(0) != 0);
}

TEST(what_a_friends_line_took_isnt_counted_again)
{
    coop::LineTakings t;
    t.Said(1, 5, 4);
    CHECK(t.Left(1, 0x144C3E, 100) == 100);
    t.Took(1, 5, 0x144C3E, 100);
    t.Took(1, 0, 0xF, 7);   // no number: nothing to tell it by
    CHECK(t.Left(1, 0x144C3E, 100) == 0 && t.Left(1, 0xF, 7) == 7 && t.Left(2, 0x144C3E, 100) == 100);
    t.Said(1, 6, 4);   // it hadn't heard line 5's answer when it counted
    CHECK(t.Left(1, 0x144C3E, 100) == 0 && t.Left(1, 0x144C3E, 130) == 30);
    t.Took(1, 6, 0x144C3E, 30);
    t.Said(1, 7, 5);
    CHECK(t.Left(1, 0x144C3E, 30) == 0 && t.Left(1, 0x144C3E, 50) == 20);
    t.Said(1, 8, 7);
    CHECK(t.Left(1, 0x144C3E, 50) == 50);

    t.Took(1, 0xFFFF, 0xF, 10);   // the numbers start over
    t.Said(1, 1, 0xFFFE);
    CHECK(t.Left(1, 0xF, 10) == 0);
    t.Said(1, 2, 1);
    CHECK(t.Left(1, 0xF, 10) == 10);
    t.Took(1, 50, 0xF, 10);
    t.Said(1, 1, 0);   // left and came back
    CHECK(t.Left(1, 0xF, 10) == 10);
    t.Took(2, 3, 0xF, 10);
    t.Clear();
    CHECK(t.Left(2, 0xF, 10) == 10);

    coop::LineAnswers wait;
    CHECK(wait.Heard() == 0);
    uint16_t begin = wait.Sent(0);
    wait.Sent(0);
    wait.Answered(begin);
    CHECK(wait.Heard() == begin);
}

TEST(a_partys_quest_item_counts_for_all_and_is_taken_once)
{
    using coop::Holder;
    auto takes = [](int32_t count, int32_t own, std::vector<Holder> others) {
        std::string out;
        for (const Holder& h : coop::TakeFromOthers(count, own, others))
            out += std::to_string(h.player) + ":" + std::to_string(h.count) + " ";
        return out;
    };
    CHECK(coop::MostHeld(0, {}) == 0);
    CHECK(coop::MostHeld(0, {{1, 1}}) == 1);
    CHECK(coop::MostHeld(1, {{1, 1}, {2, 1}}) == 1);   // each has one: a line that wants exactly one still fits
    CHECK(coop::MostHeld(5, {{1, 3}}) == 5);
    CHECK(takes(1, 0, {{1, 1}}) == "1:1 ");
    CHECK(takes(1, 1, {{1, 1}}) == "1:1 ");   // each was given one: both go, or it could be handed over twice
    CHECK(takes(1, 1, {{1, 2}}).empty());   // the one talking has it: the other keeps theirs
    CHECK(takes(1, 3, {{1, 3}}).empty() && takes(3, 3, {{1, 3}, {2, 1}}) == "1:3 ");
    CHECK(takes(1, 0, {{0, 1}, {2, 1}}) == "0:1 ");   // from one of them, not both
    CHECK(takes(5, 2, {{0, 2}, {2, 9}}) == "0:2 2:1 ");
    CHECK(takes(5, 0, {{1, 2}}) == "1:2 ");
    CHECK(takes(0, 0, {{1, 2}}).empty() && takes(1, 0, {}).empty() && takes(1, -3, {{1, 4}}) == "1:1 ");
}

TEST(a_friends_line_is_answered_and_script_variables_and_items_reach_everyone)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyItems(PartyItems{0, {{0x104A2D, 1}}, {}});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    a.SetMyItems(PartyItems{0, {{0x15169, 3}}, {0x1000}});
    uint8_t idA = a.MyPlayerId(), idB = b.MyPlayerId();
    CHECK(RunUntil({&host, &a, &b}, [&] {
        auto has = [](const coop::Coop& c, uint8_t player, uint32_t form) {
            auto it = c.PartyItems().find(player);
            return it != c.PartyItems().end() && !it->second.items.empty() && it->second.items[0].form == form;
        };
        return has(a, 0, 0x104A2D) && has(b, 0, 0x104A2D) && has(b, idA, 0x15169) && has(host, idA, 0x15169);
    }));
    CHECK(!a.PartyItems().count(idA));

    std::vector<ScriptVar> sent, gotA, gotB;
    for (uint32_t i = 0; i < 600; ++i)
        sent.push_back({0x3000 + i, 1, i});
    a.AskScriptVars();
    std::vector<uint8_t> asks;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (uint8_t p : host.TakeScriptVarAsks()) asks.push_back(p);
        return !asks.empty();
    }));
    CHECK(asks == std::vector<uint8_t>{idA});
    host.SendScriptVars(sent, idA);
    host.SendScriptVars({{0x80664, 25, 3}});
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (const ScriptVar& v : a.TakeScriptVars()) gotA.push_back(v);
        for (const ScriptVar& v : b.TakeScriptVars()) gotB.push_back(v);
        return gotA.size() >= sent.size() + 1 && !gotB.empty();
    }));
    CHECK(gotA.size() == sent.size() + 1 && std::equal(sent.begin(), sent.end(), gotA.begin()));
    CHECK(gotB == (std::vector<ScriptVar>{{0x80664, 25, 3}}));

    // refused (nobody is talking): answered at once, so that nobody waits
    b.SendDialogueLine({0x10F1A2, true, 0x222222, 9, {{0x104A2D, 1}}});
    std::vector<uint16_t> answers;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (uint16_t seq : b.TakeLineAnswers()) answers.push_back(seq);
        return !answers.empty();
    }));
    CHECK(answers == std::vector<uint16_t>{9} && host.TakeDialogueLines().empty());
    host.AnswerLine(idB, 10);
    CHECK(RunUntil({&host, &a, &b}, [&] { return b.TakeLineAnswers() == std::vector<uint16_t>{10}; }));
    CHECK(a.TakeLineAnswers().empty());

    b.Stop();
    a.Stop();
    CHECK(RunUntil({&host}, [&] { return host.PartyItems().empty(); }));
    host.Stop();
}

TEST(quest_news_says_what_the_game_would_have_shown)
{
    QuestState before{0x10A214, 0x00, 0, {}, {{3, 0}, {5, 0}}};
    QuestState after{0x10A214, 0x21, 5, {5}, {{3, 1}, {5, 0}}};
    coop::QuestNews news = coop::CompareQuest(before, after);
    CHECK((news.added && !news.completed && news.shown == std::vector<uint32_t>{3} && news.finished.empty()));
    QuestState later{0x10A214, 0x22, 10, {5, 10}, {{3, 3}, {5, 1}}};
    news = coop::CompareQuest(after, later);
    CHECK((!news.added && news.completed && news.shown == std::vector<uint32_t>{5} &&
        news.finished == std::vector<uint32_t>{3}));
    news = coop::CompareQuest(later, later);
    CHECK(!news.added && !news.completed && !news.failed && news.shown.empty() && news.finished.empty());
}

TEST(quests_reach_friends_and_joins_are_counted)
{
    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(host.Joins() == 0);
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(host.Joins() == 1);
    std::vector<QuestState> sent;
    for (uint32_t i = 0; i < 40; ++i)
        sent.push_back({0x2000 + i, 0x21, 10, {10}, {{10, 1}}});
    host.SendQuestStates(sent);
    std::vector<QuestState> got;
    CHECK(RunUntil({&host, &buddy}, [&] {
        for (auto& q : buddy.TakeQuestStates())
            got.push_back(q);
        return got.size() >= sent.size();
    }));
    CHECK(got == sent);
    buddy.Stop();
    host.Stop();
}

namespace
{
    std::string HexOf(const coop::Sha256::Digest& d)
    {
        std::string s;
        char b[3];
        for (uint8_t v : d)
        {
            std::snprintf(b, sizeof(b), "%02x", v);
            s += b;
        }
        return s;
    }

    net::ModFile Mod(const std::string& name, net::ModKind kind, uint64_t size, uint8_t print = 0)
    {
        net::ModFile f;
        f.name = name;
        f.kind = kind;
        f.size = size;
        f.hashed = print != 0;
        f.hash.fill(print);
        return f;
    }

    coop::ModList SomeMods()
    {
        using net::ModKind;
        return {Mod("FalloutNV.esm", ModKind::Plugin, 100), Mod("DeadMoney.esm", ModKind::Plugin, 50),
            Mod("Cool Mod.esp", ModKind::Plugin, 10, 7), Mod("Cool Mod - Main.bsa", ModKind::Archive, 2000, 8),
            Mod("Fallout - Meshes.bsa", ModKind::Archive, 9000), Mod("jip_nvse.dll", ModKind::Dll, 300, 9)};
    }
}

TEST(sha256_matches_the_standard)
{
    CHECK(HexOf(coop::Sha256::Of("", 0)) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(HexOf(coop::Sha256::Of("abc", 3)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char* two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(HexOf(coop::Sha256::Of(two, std::strlen(two))) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    coop::Sha256 h;
    std::string chunk(997, 'a');
    size_t left = 1000000;
    while (left)
    {
        size_t n = left < chunk.size() ? left : chunk.size();
        h.Add(chunk.data(), n);
        left -= n;
    }
    CHECK(HexOf(h.Finish()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(mod_lists_round_trip_and_bad_names_are_dropped)
{
    using net::ModKind;
    ModFiles m;
    m.last = true;
    m.files = SomeMods();
    m.files[0].size = 0x1'2345'6789ull;
    Bytes b = Encode(m);
    Reader r(b);
    MsgType t;
    ModFiles got;
    CHECK(r.Type(t) && t == MsgType::ModFiles && Decode(r, got) && got.last && got.files.size() == m.files.size());
    for (size_t i = 0; i < m.files.size(); ++i)
        CHECK(got.files[i].name == m.files[i].name && got.files[i].kind == m.files[i].kind &&
            got.files[i].size == m.files[i].size && got.files[i].hashed == m.files[i].hashed &&
            got.files[i].hash == m.files[i].hash);

    for (const char* bad : {"..\\evil.esp", "a/b.esp", "C:evil.esp", "CON.esp", "nul .esp", "evil.dll", "evil.esp ",
        ".esp", "x?.esp", "evil.esp.exe", "COM\xB9.esp", "lpt\xB2.esp", "COM0.esp", "CONIN$.esp", "conout$.esp"})
    {
        ModFiles one;
        one.files = {Mod(bad, ModKind::Plugin, 1)};
        Bytes e = Encode(one);
        Reader er(e);
        ModFiles out;
        CHECK(er.Type(t) && !Decode(er, out));
    }
    CHECK(net::IsPlainModFileName("Real Time Menus - Fixes.esm", ModKind::Plugin));
    CHECK(net::IsPlainModFileName("DeadMoney - Main.BSA", ModKind::Archive));
    CHECK(!net::IsPlainModFileName("DeadMoney - Main.bsa", ModKind::Plugin));
    CHECK(net::IsPlainModFileName("jip_nvse.dll", ModKind::Dll));
    CHECK(net::IsPlainModFileName("COM10.esp", ModKind::Plugin) && net::IsPlainModFileName("Commonwealth.esp",
        ModKind::Plugin) && net::IsPlainModFileName("LPTX.esp", ModKind::Plugin));

    {
        ModFiles big;
        big.files = {Mod("Big.esp", ModKind::Plugin, 1ull << 63)};
        Bytes e = Encode(big);
        Reader er(e);
        ModFiles out;
        CHECK(er.Type(t) && !Decode(er, out));
        big.files = {Mod("Big.esp", ModKind::Plugin, net::kMaxModFileSize)};
        Bytes ok = Encode(big);
        Reader okr(ok);
        CHECK(okr.Type(t) && Decode(okr, out) && out.files[0].size == net::kMaxModFileSize);
    }

    Bytes cut = Encode(m);
    cut.pop_back();
    Reader cr(cut);
    CHECK(cr.Type(t) && !Decode(cr, got));
}

TEST(tale_of_two_wastelands_files_count_by_name_or_size_and_are_never_sent)
{
    CHECK(coop::IsMadeFromOwnGame("TaleOfTwoWastelands.esm") && coop::IsMadeFromOwnGame("taleoftwowastelands - main.bsa"));
    CHECK(coop::IsMadeFromOwnGame("YUPTTW.esm") && coop::IsMadeFromOwnGame("ThePitt - Sounds.bsa"));
    CHECK(!coop::IsMadeFromOwnGame("Cool Mod.esp") && !coop::IsMadeFromOwnGame("Cool Mod - Main.bsa"));
    CHECK(!coop::IsMadeFromOwnGame("Fallout - Meshes.bsa"));
    CHECK(coop::IsMadeFromOwnGame("Fallout3.esm") && coop::IsMadeFromOwnGame("Fallout3 - Meshes.bsa"));
    using net::ModKind;
    auto file = [](const char* name, ModKind kind, uint64_t size) {
        net::ModFile f;
        f.name = name;
        f.kind = kind;
        f.size = size;
        return f;
    };
    coop::ModList host{file("FalloutNV.esm", ModKind::Plugin, 100), file("TaleOfTwoWastelands.esm", ModKind::Plugin, 500),
        file("TaleOfTwoWastelands - Main.bsa", ModKind::Archive, 690142)};
    coop::ModList mine = host;
    mine[2].size = 675327;
    CHECK(!coop::CompareMods(host, mine).Any() && coop::ModsFingerprint(host) == coop::ModsFingerprint(mine));
    mine[1].size = 499;
    CHECK(coop::CompareMods(host, mine).different.size() == 1);
    mine = host;
    mine.pop_back();
    CHECK(coop::CompareMods(host, mine).missing.size() == 1);
    CHECK(coop::ModsFingerprint(host) != coop::ModsFingerprint(mine));
}

TEST(mod_differences_are_found_and_described)
{
    using net::ModKind;
    coop::ModList host = SomeMods(), mine = SomeMods();
    CHECK(!coop::CompareMods(host, mine).Any());
    CHECK(coop::ModsFingerprint(host) == coop::ModsFingerprint(mine));
    mine[2].name = "COOL MOD.ESP";
    CHECK(!coop::CompareMods(host, mine).Any());
    CHECK(coop::ModsFingerprint(host) == coop::ModsFingerprint(mine));

    mine[5].hash.fill(1);
    coop::ModDifference d = coop::CompareMods(host, mine);
    CHECK(d.Any() && !d.Blocks() && d.differentDlls == std::vector<std::string>{"jip_nvse.dll"});
    CHECK(coop::ModsFingerprint(host) == coop::ModsFingerprint(mine));
    CHECK(coop::DescribeForScreen(d, "Alex").find("Joined") == 0);

    mine = SomeMods();
    mine[2].hash.fill(1);
    mine.erase(mine.begin() + 3);
    mine.insert(mine.begin() + 3, Mod("Mine.esp", ModKind::Plugin, 5, 2));
    mine.pop_back();
    d = coop::CompareMods(host, mine);
    CHECK(d.Blocks() && !d.orderDiffers);
    CHECK(d.different == std::vector<std::string>{"Cool Mod.esp"});
    CHECK(d.differentHow == std::vector<std::string>{"same size, other contents"});
    CHECK(d.missing == std::vector<std::string>{"Cool Mod - Main.bsa"});
    CHECK(d.extra == std::vector<std::string>{"Mine.esp"});
    CHECK(d.missingDlls == std::vector<std::string>{"jip_nvse.dll"});
    CHECK(coop::ModsFingerprint(host) != coop::ModsFingerprint(mine));
    std::string text = coop::DescribeForScreen(d, "Alex");
    CHECK(text.find("Alex's") != std::string::npos && text.find("Mine.esp") != std::string::npos &&
        text.find("install by hand: jip_nvse.dll") != std::string::npos);
    CHECK(coop::DescribeForLog(d).size() == 4);

    mine = SomeMods();
    mine[0].size = 1234567;
    d = coop::CompareMods(host, mine);
    CHECK(d.different == std::vector<std::string>{"FalloutNV.esm"});
    CHECK(coop::DescribeForScreen(d, "Alex").find(
        "Different version: FalloutNV.esm (the host's is 100 bytes, yours 1,234,567 bytes)") != std::string::npos);
    CHECK(coop::DescribeForLog(d) == std::vector<std::string>{
        "different version: FalloutNV.esm (the host's is 100 bytes, yours 1,234,567 bytes)"});

    mine = SomeMods();
    mine[4].size = 8000;
    CHECK(!coop::CompareMods(host, mine).Any() && coop::ModsFingerprint(host) == coop::ModsFingerprint(mine));
    mine.erase(mine.begin() + 4);
    CHECK(coop::CompareMods(host, mine).missing == std::vector<std::string>{"Fallout - Meshes.bsa"});
    CHECK(coop::ModsFingerprint(host) != coop::ModsFingerprint(mine));
    mine = SomeMods();
    mine[3].hash.fill(1);
    CHECK(coop::CompareMods(host, mine).different == std::vector<std::string>{"Cool Mod - Main.bsa"});

    mine = SomeMods();
    std::swap(mine[1], mine[2]);
    d = coop::CompareMods(host, mine);
    CHECK(d.orderDiffers && d.missing.empty() && d.extra.empty() && d.Blocks());
    CHECK(d.orderAt == 2 && d.orderHost == "DeadMoney.esm" && d.orderMine == "Cool Mod.esp");
    CHECK(coop::DescribeForScreen(d, "Alex").find("from plugin 2: Alex's has DeadMoney.esm there, yours Cool Mod.esp") !=
        std::string::npos);
    CHECK(coop::DescribeForLog(d) == std::vector<std::string>{
        "the load order is different from plugin 2: the host has DeadMoney.esm there, we have Cool Mod.esp"});
    CHECK(coop::ModsFingerprint(host) != coop::ModsFingerprint(mine));

    CHECK(coop::ArchiveBelongsTo("DeadMoney - Main.bsa", "DeadMoney.esm"));
    CHECK(coop::ArchiveBelongsTo("cool mod.bsa", "Cool Mod.esp"));
    CHECK(!coop::ArchiveBelongsTo("Cool Mods - Main.bsa", "Cool Mod.esp"));
    CHECK(!coop::ArchiveBelongsTo("Cool Mod Main.bsa", "Cool Mod.esp"));
    CHECK(coop::IsGameArchive("Fallout - Voices1.bsa") && coop::IsGameArchive("Update.bsa"));
    CHECK(!coop::IsGameArchive("Cool Mod.bsa"));
}

TEST(the_mod_scan_finds_what_the_game_loads)
{
    char temp[MAX_PATH];
    GetTempPathA(MAX_PATH, temp);
    std::string data = std::string(temp) + "nvcoop_scan_test-" + std::to_string(GetCurrentProcessId()) + "\\";
    std::string dlls = data + "NVSE\\Plugins\\";
    CreateDirectoryA(data.c_str(), nullptr);
    CreateDirectoryA((data + "NVSE").c_str(), nullptr);
    CreateDirectoryA(dlls.c_str(), nullptr);
    auto write = [](const std::string& path, const std::string& text)
    {
        FILE* f = nullptr;
        fopen_s(&f, path.c_str(), "wb");
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    };
    write(data + "FalloutNV.esm", "game");
    write(data + "Cool Mod.esp", "abc");
    write(data + "Cool Mod - Main.bsa", "archive");
    write(data + "Fallout - Misc.bsa", "game archive");
    write(data + "Unused.bsa", "not loaded");
    write(data + "Fallout - Invalidation.bsa", "a mod manager's");
    write(data + "Off.esp", "not active");
    write(dlls + "jip_nvse.dll", "jip");
    write(dlls + "NVCoop.dll", "ours");
    std::string cache = data + "hashes.txt";
    DeleteFileA(cache.c_str());

    coop::ModList mods = coop::ScanMods(data, {"FalloutNV.esm", "Cool Mod.esp"}, cache, "nvcoop.dll");
    CHECK(mods.size() == 5);
    if (mods.size() == 5)
    {
        CHECK(mods[0].name == "FalloutNV.esm" && !mods[0].hashed && mods[0].size == 4);
        CHECK(mods[1].name == "Cool Mod.esp" && mods[1].hashed && HexOf(mods[1].hash) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(mods[2].name == "Cool Mod - Main.bsa" && mods[2].hashed);
        CHECK(mods[3].name == "Fallout - Misc.bsa" && !mods[3].hashed);
        CHECK(mods[4].name == "jip_nvse.dll" && mods[4].kind == net::ModKind::Dll && mods[4].hashed);
    }
    CHECK(GetFileAttributesA(cache.c_str()) != INVALID_FILE_ATTRIBUTES);
    auto readAll = [](const std::string& path)
    {
        std::string text;
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "rb") == 0 && f)
        {
            char b[4096];
            size_t n;
            while ((n = std::fread(b, 1, sizeof(b), f)) > 0)
                text.append(b, n);
            std::fclose(f);
        }
        return text;
    };
    std::string cached = readAll(cache);
    coop::ModList again = coop::ScanMods(data, {"FalloutNV.esm", "Cool Mod.esp"}, cache, "nvcoop.dll");
    CHECK(coop::ModsFingerprint(again) == coop::ModsFingerprint(mods) && !coop::CompareMods(mods, again).Any());
    CHECK(readAll(cache) == cached);

    {
        WIN32_FILE_ATTRIBUTE_DATA before{};
        GetFileAttributesExA((data + "Cool Mod.esp").c_str(), GetFileExInfoStandard, &before);
        write(data + "Cool Mod.esp", "xyz");
        HANDLE h = CreateFileA((data + "Cool Mod.esp").c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, 0, nullptr);
        SetFileTime(h, nullptr, nullptr, &before.ftLastWriteTime);
        CloseHandle(h);
        coop::ModList edited = coop::ScanMods(data, {"FalloutNV.esm", "Cool Mod.esp"}, cache, "nvcoop.dll");
        CHECK(edited.size() == 5 && edited[1].size == 3 && HexOf(edited[1].hash) ==
            "3608bca1e44ea6c4d268eb6db02260269892c0b42b86bbf1e77a6fa16c3c9282");
        write(data + "Cool Mod.esp", "abc");
    }

    write(data + "TaleOfTwoWastelands.esm", "ttw");
    write(data + "TaleOfTwoWastelands - Main.bsa", "fallout 3's");
    coop::ModList ttw = coop::ScanMods(data, {"FalloutNV.esm", "TaleOfTwoWastelands.esm"}, cache, "nvcoop.dll");
    CHECK(ttw.size() == 5);
    if (ttw.size() == 5)
    {
        CHECK(ttw[1].name == "TaleOfTwoWastelands.esm" && !ttw[1].hashed && ttw[1].size == 3);
        CHECK(ttw[3].name == "TaleOfTwoWastelands - Main.bsa" && ttw[3].kind == net::ModKind::Archive && !ttw[3].hashed);
    }

    for (const char* f : {"FalloutNV.esm", "Cool Mod.esp", "Cool Mod - Main.bsa", "Fallout - Misc.bsa", "Unused.bsa",
        "Off.esp", "hashes.txt", "TaleOfTwoWastelands.esm", "TaleOfTwoWastelands - Main.bsa", "Fallout - Invalidation.bsa"})
        DeleteFileA((data + f).c_str());
    DeleteFileA((dlls + "jip_nvse.dll").c_str());
    DeleteFileA((dlls + "NVCoop.dll").c_str());
    RemoveDirectoryA(dlls.c_str());
    RemoveDirectoryA((data + "NVSE").c_str());
    RemoveDirectoryA(data.c_str());
}

TEST(a_friend_with_other_mods_is_kept_out_and_shown_what_differs)
{
    coop::ModList theirs = SomeMods();
    theirs[2].hash.fill(1);

    Bytes b = Encode(Hello{kProtocolVersion, "Courier", true, coop::ModsFingerprint(theirs)});
    Reader r(b);
    MsgType t;
    Hello h;
    CHECK(r.Type(t) && Decode(r, h) && h.hasMods && h.mods == coop::ModsFingerprint(theirs));

    coop::Coop host, buddy;
    host.SetMods(SomeMods());
    buddy.SetMods(theirs);
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    std::string report;
    CHECK(RunUntil({&host, &buddy}, [&] { report = buddy.TakeModQuestion(); return !report.empty(); }));
    CHECK(buddy.GetFriendState() == coop::FriendState::FixingMods);
    CHECK(report.find("can't join") != std::string::npos && report.find("Cool Mod.esp") != std::string::npos);
    buddy.Stop();
    host.Stop();

    coop::ModList otherDll = SomeMods();
    otherDll[5].hash.fill(1);
    coop::Coop host2, buddy2;
    host2.SetMods(SomeMods());
    buddy2.SetMods(otherDll);
    CHECK(host2.Host(kTestPort, "Host"));
    CHECK(buddy2.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host2, &buddy2}, [&] { return buddy2.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(buddy2.TakeModReport().find("jip_nvse.dll") != std::string::npos);
    buddy2.Stop();
    host2.Stop();
}

namespace
{
    std::string TempFolder(const char* name)
    {
        char temp[MAX_PATH];
        GetTempPathA(MAX_PATH, temp);
        return std::string(temp) + name + "-" + std::to_string(GetCurrentProcessId()) + "\\";
    }

    void WriteFile(const std::string& path, const std::string& text)
    {
        FILE* f = nullptr;
        fopen_s(&f, path.c_str(), "wb");
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }

    std::string ReadFile(const std::string& path)
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "rb") != 0 || !f)
            return "(none)";
        std::string text;
        char b[4096];
        size_t n;
        while ((n = std::fread(b, 1, sizeof(b), f)) > 0)
            text.append(b, n);
        std::fclose(f);
        return text;
    }

    void RemoveTree(const std::string& folder)
    {
        WIN32_FIND_DATAA found;
        HANDLE h = FindFirstFileA((folder + "*").c_str(), &found);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                std::string name = found.cFileName;
                if (name == "." || name == "..")
                    continue;
                if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    RemoveTree(folder + name + "\\");
                else
                    DeleteFileA((folder + name).c_str());
            } while (FindNextFileA(h, &found));
            FindClose(h);
        }
        RemoveDirectoryA(folder.c_str());
    }
}

namespace
{
    struct FakeSteamNet;
    class FakeSteam : public net::SteamApi
    {
    public:
        FakeSteam(FakeSteamNet& net, net::SteamId id);
        ~FakeSteam() override;
        net::SteamId Me() override { return m_id; }
        bool Send(net::SteamId to, const uint8_t* data, uint32_t size, bool, int channel) override;
        bool Read(Bytes& out, net::SteamId& from, int channel) override
        {
            auto& in = m_inbox[channel & 1];
            if (in.empty())
                return false;
            from = in.front().first;
            out = std::move(in.front().second);
            in.pop_front();
            return true;
        }
        void Accept(net::SteamId who) override
        {
            m_accepted.insert(who);
            for (size_t i = 0; i < m_held.size();)
                if (std::get<0>(m_held[i]) == who)
                {
                    m_inbox[std::get<1>(m_held[i])].push_back({who, std::move(std::get<2>(m_held[i]))});
                    m_held.erase(m_held.begin() + i);
                }
                else
                    ++i;
        }
        bool IsFriend(net::SteamId who) override { return friends.count(who) != 0; }
        bool TakeSessionRequest(net::SteamId& who) override
        {
            if (m_requests.empty())
                return false;
            who = m_requests.front();
            m_requests.pop_front();
            return true;
        }
        bool TakeConnectFail(net::SteamId&, uint8_t&) override { return false; }

        void Arrive(net::SteamId from, int channel, Bytes data)
        {
            if (m_accepted.count(from))
                return m_inbox[channel].push_back({from, std::move(data)});
            bool asked = false;
            for (auto& h : m_held)
                asked |= std::get<0>(h) == from;
            m_held.emplace_back(from, channel, std::move(data));
            if (!asked)
                m_requests.push_back(from);
        }

        std::set<net::SteamId> friends;
        std::set<net::SteamId> m_accepted;

    private:
        FakeSteamNet& m_net;
        net::SteamId m_id;
        std::deque<std::pair<net::SteamId, Bytes>> m_inbox[2];
        std::vector<std::tuple<net::SteamId, int, Bytes>> m_held;
        std::deque<net::SteamId> m_requests;
    };

    struct FakeSteamNet
    {
        std::map<net::SteamId, FakeSteam*> users;
    };

    FakeSteam::FakeSteam(FakeSteamNet& net, net::SteamId id) : m_net(net), m_id(id) { net.users[id] = this; }
    FakeSteam::~FakeSteam() { m_net.users.erase(m_id); }

    bool FakeSteam::Send(net::SteamId to, const uint8_t* data, uint32_t size, bool, int channel)
    {
        m_accepted.insert(to);
        auto it = m_net.users.find(to);
        if (it != m_net.users.end())
            it->second->Arrive(m_id, channel & 1, Bytes(data, data + size));
        return true;
    }

    bool PumpUntil(std::vector<std::pair<net::SteamSession*, std::vector<net::Event>*>> sessions,
        const std::function<bool()>& done, uint32_t limitMs = 3000)
    {
        for (uint32_t start = GetTickCount(); GetTickCount() - start < limitMs;)
        {
            for (auto& [s, got] : sessions)
            {
                net::Event e;
                while (s->Poll(e))
                    got->push_back(std::move(e));
            }
            if (done())
                return true;
            Sleep(5);
        }
        return false;
    }

    bool Has(const std::vector<net::Event>& events, net::Event::Kind kind, net::PeerId peer)
    {
        for (const net::Event& e : events)
            if (e.kind == kind && e.peer == peer)
                return true;
        return false;
    }
}

TEST(steam_friends_connect_and_strangers_dont)
{
    FakeSteamNet net;
    FakeSteam hostSteam(net, 100), buddySteam(net, 200), strangerSteam(net, 300);
    hostSteam.friends = {200};
    net::SteamSession host(hostSteam), buddy(buddySteam), stranger(strangerSteam);
    CHECK(host.StartHost(4));
    CHECK(buddy.StartClient(100));
    stranger.SetTimeouts(15000, 400);
    CHECK(stranger.StartClient(100));
    std::vector<net::Event> h, b, x;
    CHECK(PumpUntil({{&host, &h}, {&buddy, &b}, {&stranger, &x}}, [&] {
        return Has(b, net::Event::Kind::Connected, 1) && Has(x, net::Event::Kind::Disconnected, 1); }));
    CHECK(Has(h, net::Event::Kind::Connected, 1) && h[0].from == "steam:200");
    CHECK(!Has(x, net::Event::Kind::Connected, 1) && !Has(h, net::Event::Kind::Connected, 2));
    CHECK(!hostSteam.m_accepted.count(300));

    buddy.Send(1, Bytes{1, 2, 3});
    host.Send(1, Bytes(5000, 7), false);
    h.clear();
    b.clear();
    CHECK(PumpUntil({{&host, &h}, {&buddy, &b}}, [&] {
        return Has(h, net::Event::Kind::Received, 1) && Has(b, net::Event::Kind::Received, 1); }));
    CHECK(h.back().data == (Bytes{1, 2, 3}) && b.back().data.size() == 5000);

    host.Send(1, Bytes{9, 9});
    host.Disconnect(1);
    b.clear();
    CHECK(PumpUntil({{&host, &h}, {&buddy, &b}}, [&] { return Has(b, net::Event::Kind::Disconnected, 1); }));
    CHECK(b.size() == 2 && b[0].kind == net::Event::Kind::Received && b[0].data == (Bytes{9, 9}));

    CHECK(buddy.StartClient(100));
    h.clear();
    b.clear();
    CHECK(PumpUntil({{&host, &h}, {&buddy, &b}}, [&] { return Has(b, net::Event::Kind::Connected, 1); }));
    CHECK(Has(h, net::Event::Kind::Connected, 2));
}

TEST(a_silent_steam_friend_is_dropped)
{
    FakeSteamNet net;
    FakeSteam hostSteam(net, 100);
    hostSteam.friends = {200};
    net::SteamSession host(hostSteam);
    host.SetTimeouts(500, 20000);
    CHECK(host.StartHost(4));
    std::vector<net::Event> h, b;
    {
        FakeSteam buddySteam(net, 200);
        net::SteamSession buddy(buddySteam);
        CHECK(buddy.StartClient(100));
        CHECK(PumpUntil({{&host, &h}, {&buddy, &b}}, [&] { return Has(b, net::Event::Kind::Connected, 1); }));
        buddySteam.friends.clear();
        net.users.erase(200);
    }
    CHECK(PumpUntil({{&host, &h}}, [&] { return Has(h, net::Event::Kind::Disconnected, 1); }));
}

TEST(our_own_pause_isnt_their_silence_and_floods_wait)
{
    FakeSteamNet net;
    FakeSteam hostSteam(net, 100), buddySteam(net, 200);
    hostSteam.friends = {200};
    net::SteamSession host(hostSteam), buddy(buddySteam);
    host.SetTimeouts(1000, 20000);
    CHECK(host.StartHost(4));
    CHECK(buddy.StartClient(100));
    std::vector<net::Event> h, b;
    CHECK(PumpUntil({{&host, &h}, {&buddy, &b}}, [&] { return Has(b, net::Event::Kind::Connected, 1); }));

    Sleep(2500);
    h.clear();
    PumpUntil({{&host, &h}, {&buddy, &b}}, [] { return false; }, 300);
    CHECK(!Has(h, net::Event::Kind::Disconnected, 1));

    for (int i = 0; i < 1000; ++i)
        buddy.Send(1, Bytes{1, 2});
    int first = 0;
    net::Event e;
    while (host.Poll(e))
        first += e.kind == net::Event::Kind::Received;
    CHECK(first > 0 && first <= net::SteamSession::kMaxPacketsPerPoll);
    int total = first;
    for (int frame = 0; frame < 10; ++frame)
        while (host.Poll(e))
            total += e.kind == net::Event::Kind::Received;
    CHECK(total == 1000);
}

TEST(coop_runs_over_steam)
{
    FakeSteamNet net;
    FakeSteam hostSteam(net, 100), buddySteam(net, 200);
    hostSteam.friends = {200};
    auto hostNet = std::make_unique<net::SteamSession>(hostSteam);
    auto buddyNet = std::make_unique<net::SteamSession>(buddySteam);
    CHECK(hostNet->StartHost(coop::kMaxFriends + 2));
    CHECK(buddyNet->StartClient(100));
    coop::Coop host, buddy;
    host.SetMods(SomeMods());
    buddy.SetMods(SomeMods());
    host.HostOn(std::move(hostNet), "Host");
    buddy.JoinOn(std::move(buddyNet), "Buddy");
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(buddy.NameOf(0) == "Host");
    buddy.Stop();
    host.Stop();
}

TEST(only_who_the_host_lets_in_joins)
{
    coop::Coop host;
    host.SetMods(SomeMods());
    host.SetAutoApprove(false);
    CHECK(host.Host(kTestPort, "Host"));

    coop::Coop buddy;
    buddy.SetMods(SomeMods());
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    std::vector<coop::JoinAsk> asks;
    CHECK(RunUntil({&host, &buddy}, [&] { asks = host.TakeJoinAsks(); return !asks.empty(); }));
    CHECK(asks.size() == 1 && asks[0].name == "Buddy" && !asks[0].wantsFiles && host.StillAsking(asks[0].id));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.TakeAskingHost(); }));
    CHECK(buddy.GetFriendState() == coop::FriendState::WaitingForWelcome && host.Joins() == 0);
    host.AnswerJoin(asks[0].id, false);
    CHECK(!host.StillAsking(asks[0].id));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Rejected; }));
    CHECK(buddy.TakeRejectReason().find("said no") != std::string::npos);
    buddy.Stop();

    coop::Coop buddy2;
    buddy2.SetMods(SomeMods());
    CHECK(buddy2.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy2}, [&] { asks = host.TakeJoinAsks(); return !asks.empty(); }));
    host.AnswerJoin(asks[0].id, true);
    CHECK(RunUntil({&host, &buddy2}, [&] { return buddy2.GetFriendState() == coop::FriendState::Joined; }));
    buddy2.Stop();
    coop::Coop buddy3;
    buddy3.SetMods(SomeMods());
    CHECK(buddy3.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy3}, [&] { return buddy3.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(host.TakeJoinAsks().empty());
    buddy3.Stop();

    coop::ModList theirs = SomeMods();
    theirs[2].hash.fill(1);
    coop::Coop other;
    other.SetMods(theirs);
    CHECK(other.Join("127.0.0.1", kTestPort, "Other"));
    CHECK(RunUntil({&host, &other}, [&] { asks = host.TakeJoinAsks(); return !asks.empty(); }));
    CHECK(asks[0].name == "Other" && asks[0].wantsFiles);
    CHECK(other.TakeModQuestion().empty());
    host.AnswerJoin(asks[0].id, true);
    CHECK(RunUntil({&host, &other}, [&] { return !other.TakeModQuestion().empty(); }));
    other.Stop();
    host.Stop();
}

TEST(the_main_menu_only_compares_mods)
{
    Bytes b = Encode(Hello{kProtocolVersion, "Courier", true, coop::ModsFingerprint(SomeMods()), true});
    Reader r(b);
    MsgType t;
    Hello h;
    CHECK(r.Type(t) && Decode(r, h) && h.checkOnly && h.hasMods);

    Bytes mb = Encode(ModsMatch{"Alex", "Quicksave"});
    Reader mr(mb);
    ModsMatch match;
    CHECK(mr.Type(t) && t == MsgType::ModsMatch && Decode(mr, match) && match.hostName == "Alex" &&
        match.save == "Quicksave");
    Bytes nameless = Encode(ModsMatch{"", "Quicksave"});
    Reader nr(nameless);
    CHECK(nr.Type(t) && !Decode(nr, match));

    coop::Coop host, buddy;
    host.SetMods(SomeMods());
    host.SetCurrentSave("Save 3");
    buddy.SetMods(SomeMods());
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy", true));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.ModsMatched(); }));
    CHECK(buddy.GetRole() == coop::Role::None);
    CHECK(buddy.MatchedHost().hostName == "Host" && buddy.MatchedHost().save == "Save 3");
    CHECK(RunUntil({&host}, [&] { return host.Joins() == 0; }));
    buddy.Stop();
    host.SetCurrentSave("Save\" ; quit");
    coop::Coop sneaky;
    sneaky.SetMods(SomeMods());
    CHECK(sneaky.Join("127.0.0.1", kTestPort, "Buddy", true));
    CHECK(RunUntil({&host, &sneaky}, [&] { return sneaky.ModsMatched(); }));
    CHECK(sneaky.MatchedHost().save.empty());
    sneaky.Stop();

    coop::ModList theirs = SomeMods();
    theirs[2].hash.fill(1);
    coop::Coop buddy2;
    buddy2.SetMods(theirs);
    CHECK(buddy2.Join("127.0.0.1", kTestPort, "Buddy", true));
    std::string question;
    CHECK(RunUntil({&host, &buddy2}, [&] { question = buddy2.TakeModQuestion(); return !question.empty(); }));
    CHECK(question.find("Cool Mod.esp") != std::string::npos && !buddy2.ModsMatched());
    buddy2.Stop();
    host.Stop();
}

TEST(mod_file_pieces_round_trip_and_checks)
{
    Bytes b = Encode(ModFileAsk{3, 2ull * kModPieceSize});
    Reader r(b);
    MsgType t;
    ModFileAsk ask;
    CHECK(r.Type(t) && t == MsgType::ModFileAsk && Decode(r, ask) && ask.index == 3 && ask.offset == 2ull * kModPieceSize);
    Bytes odd = Encode(ModFileAsk{3, 100});
    Reader ro(odd);
    CHECK(ro.Type(t) && !Decode(ro, ask));

    ModPiece piece{2, kModPieceSize, true, Bytes(100, 7)};
    Bytes pb = Encode(piece);
    Reader pr(pb);
    ModPiece got;
    CHECK(pr.Type(t) && Decode(pr, got) && got.index == 2 && got.offset == kModPieceSize && got.ok &&
        got.data == piece.data);
    Bytes big = pb;
    big[12] = 0xFF;
    big[13] = 0xFF;
    Reader br(big);
    CHECK(br.Type(t) && !Decode(br, got));
}

TEST(a_download_is_checked_against_the_hosts_list)
{
    std::string folder = TempFolder("nvcoop_download_test");
    RemoveTree(folder);
    std::string content(kModPieceSize + 500, 'x');
    net::ModFile f = Mod("Cool Mod.esp", net::ModKind::Plugin, content.size());
    f.hashed = true;
    f.hash = coop::Sha256::Of(content.data(), content.size());
    net::ModFile empty = Mod("Empty.esp", net::ModKind::Plugin, 0);
    empty.hashed = true;
    empty.hash = coop::Sha256::Of("", 0);

    coop::ModDownload d;
    CHECK(d.Start({{4, f}, {5, empty}}, folder));
    std::vector<ModFileAsk> asks;
    d.Asks(asks);
    CHECK(asks.size() == 2 && asks[0].index == 4 && asks[1].offset == kModPieceSize);
    CHECK(d.Got({4, 0, true, Bytes(content.begin(), content.begin() + kModPieceSize)}));
    CHECK(!d.Done());
    CHECK(d.Got({4, kModPieceSize, true, Bytes(content.begin() + kModPieceSize, content.end())}));
    CHECK(d.Done() && d.Finished() == (std::vector<std::string>{"Cool Mod.esp", "Empty.esp"}));
    CHECK(ReadFile(folder + "Cool Mod.esp") == content && d.BytesDone() == content.size());

    coop::ModDownload bad;
    net::ModFile tiny = Mod("Small.esp", net::ModKind::Plugin, 3);
    tiny.hashed = true;
    tiny.hash = coop::Sha256::Of("abc", 3);
    CHECK(bad.Start({{1, tiny}}, folder));
    asks.clear();
    bad.Asks(asks);
    CHECK(!bad.Got({1, 0, true, Bytes{'a', 'b', 'd'}}) && bad.Failed());
    CHECK(GetFileAttributesA((folder + "Small.esp").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesA((folder + "Small.esp.part").c_str()) == INVALID_FILE_ATTRIBUTES);
    for (ModPiece wrong : {ModPiece{2, 0, true, Bytes{'a', 'b', 'c'}}, ModPiece{1, kModPieceSize, true, Bytes{'a'}},
        ModPiece{1, 0, true, Bytes{'a', 'b', 'c', 'd'}}, ModPiece{1, 0, false, {}}})
    {
        coop::ModDownload w;
        CHECK(w.Start({{1, tiny}}, folder));
        asks.clear();
        w.Asks(asks);
        CHECK(!w.Got(wrong) && w.Failed());
    }
    RemoveTree(folder);
}

TEST(a_friend_fetches_the_hosts_mods_and_matches_its_load_order)
{
    std::string root = TempFolder("nvcoop_fix_test");
    RemoveTree(root);
    std::string hostData = root + "host\\", data = root + "friend\\Data\\";
    CreateDirectoryA(root.c_str(), nullptr);
    CreateDirectoryA(hostData.c_str(), nullptr);
    CreateDirectoryA((root + "friend").c_str(), nullptr);
    CreateDirectoryA(data.c_str(), nullptr);
    std::string big(3 * kModPieceSize + 17, 'b');
    WriteFile(hostData + "FalloutNV.esm", "game");
    WriteFile(hostData + "Cool Mod.esp", "cool v2");
    WriteFile(hostData + "New Mod.esp", "new");
    WriteFile(hostData + "New Mod - Main.bsa", big);
    WriteFile(data + "FalloutNV.esm", "game");
    WriteFile(data + "Cool Mod.esp", "cool v1");
    WriteFile(data + "Cool Mod - Old.bsa", "old archive");
    WriteFile(data + "Extra.esp", "extra");
    std::string pluginsTxt = root + "friend\\plugins.txt";
    WriteFile(pluginsTxt, "FalloutNV.esm\nCool Mod.esp\nExtra.esp\n");

    coop::ModList hostMods = coop::ScanMods(hostData, {"FalloutNV.esm", "New Mod.esp", "Cool Mod.esp"},
        root + "host.txt", "NVCoop.dll");
    coop::ModList friendMods = coop::ScanMods(data, {"FalloutNV.esm", "Cool Mod.esp", "Extra.esp"},
        root + "friend.txt", "NVCoop.dll");
    coop::Coop host, buddy;
    host.SetMods(hostMods);
    host.SetModFolders({hostData, "", "", ""});
    buddy.SetMods(friendMods);
    coop::ModFolders folders{data, root + "friend\\NVCoop Downloads\\", root + "friend\\NVCoop Backup\\now\\", pluginsTxt};
    buddy.SetModFolders(folders);
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    std::string question;
    CHECK(RunUntil({&host, &buddy}, [&] { question = buddy.TakeModQuestion(); return !question.empty(); }));
    CHECK(buddy.GetFriendState() == coop::FriendState::FixingMods);
    CHECK(question.find("Get 3 files") != std::string::npos && question.find("trust") != std::string::npos);
    buddy.AnswerModFix(true);
    std::string result;
    CHECK(RunUntil({&host, &buddy}, [&] { result = buddy.TakeModFixResult(); return !result.empty(); }));
    CHECK(result.find("Restart the game") != std::string::npos);
    CHECK(buddy.GetRole() == coop::Role::None);

    CHECK(ReadFile(data + "Cool Mod.esp") == "cool v2" && ReadFile(data + "New Mod.esp") == "new");
    CHECK(ReadFile(data + "New Mod - Main.bsa") == big);
    CHECK(ReadFile(folders.backup + "Cool Mod.esp") == "cool v1");
    CHECK(ReadFile(folders.backup + "Cool Mod - Old.bsa") == "old archive");
    CHECK(ReadFile(data + "Extra.esp") == "extra");
    CHECK(ReadFile(folders.backup + "plugins.txt") == "FalloutNV.esm\nCool Mod.esp\nExtra.esp\n");
    std::string active = ReadFile(pluginsTxt);
    CHECK(active.find("FalloutNV.esm\r\nNew Mod.esp\r\nCool Mod.esp\r\n") != std::string::npos &&
        active.find("Extra.esp") == std::string::npos);
    coop::ModList after = coop::ScanMods(data, {"FalloutNV.esm", "New Mod.esp", "Cool Mod.esp"}, root + "friend.txt",
        "NVCoop.dll");
    CHECK(coop::ModsFingerprint(after) == coop::ModsFingerprint(hostMods));
    auto written = [&](const char* name)
    {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        GetFileAttributesExA((data + name).c_str(), GetFileExInfoStandard, &a);
        return (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
    };
    CHECK(written("FalloutNV.esm") < written("New Mod.esp") && written("New Mod.esp") < written("Cool Mod.esp"));
    host.Stop();

    coop::Coop host2, buddy2;
    host2.SetMods(hostMods);
    host2.SetModFolders({hostData, "", "", ""});
    buddy2.SetMods(friendMods);
    buddy2.SetModFolders(folders);
    CHECK(host2.Host(kTestPort, "Host"));
    CHECK(buddy2.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host2, &buddy2}, [&] { return !buddy2.TakeModQuestion().empty(); }));
    buddy2.AnswerModFix(false);
    CHECK(buddy2.GetRole() == coop::Role::None);
    host2.Stop();

    coop::Coop host3, buddy3;
    host3.SetMods(hostMods);
    host3.SetModFolders({hostData, "", "", ""});
    buddy3.SetMods(friendMods);
    coop::ModFolders managed = folders;
    managed.manager = "Mod Organizer 2";
    buddy3.SetModFolders(managed);
    std::string activeBefore = ReadFile(pluginsTxt);
    CHECK(host3.Host(kTestPort, "Host"));
    CHECK(buddy3.Join("127.0.0.1", kTestPort, "Buddy"));
    std::string report;
    CHECK(RunUntil({&host3, &buddy3}, [&] { report = buddy3.TakeModReport(); return !report.empty(); }));
    CHECK(report.find("Mod Organizer 2 sets your mods: match the host's there") != std::string::npos);
    CHECK(buddy3.TakeModQuestion().empty() && buddy3.GetRole() == coop::Role::None);
    CHECK(ReadFile(pluginsTxt) == activeBefore);
    host3.Stop();
    RemoveTree(root);
}

TEST(ref_enable_messages_round_trip_and_checks)
{
    auto decodes = [](const std::vector<RefEnable>& in, std::vector<RefEnable>& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::RefEnables && Decode(r, out);
    };
    std::vector<RefEnable> in{{0x10A215, true}, {0x104C0F, false}}, out;
    CHECK(decodes(in, out) && out == in);
    CHECK(!decodes({}, out));
    CHECK(!decodes({{0, true}}, out));
    CHECK(!decodes({{0x14, true}}, out));
    CHECK(!decodes({{0xFF000801, true}}, out));
}

TEST(object_state_messages_round_trip_and_checks)
{
    auto decodes = [](const std::vector<ObjectState>& in, std::vector<ObjectState>& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::ObjectStates && Decode(r, out);
    };
    ObjectState autoDoc{0x1011F67, true, 0x10, true, 3};
    ObjectState speaker{0x1012345, true, kNoAnimGroup, false, 0};
    std::vector<ObjectState> in{autoDoc, speaker}, out;
    CHECK(decodes(in, out) && out == in);
    CHECK(!decodes({}, out));
    CHECK(!decodes({{0, true}}, out));
    CHECK(!decodes({{0x14, true}}, out));
    CHECK(!decodes({{0xFF000801, true}}, out));
    CHECK(!decodes({{0x1011F67, false, kAnimGroupCount}}, out));
    Bytes b = Encode(std::vector<ObjectState>{autoDoc});
    b[6] = 4;
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
    Bytes cut = Encode(std::vector<ObjectState>{autoDoc});
    cut.pop_back();
    Reader rc(cut);
    CHECK(rc.Type(t) && !Decode(rc, out));
    std::vector<ObjectState> many(kMaxObjectsPerMessage + 5, speaker);
    CHECK(decodes(many, out) && out.size() == kMaxObjectsPerMessage);
}

TEST(host_objects_send_changes_then_everything_again)
{
    coop::HostObjects h;
    CHECK(h.Take(1000).empty());
    CHECK(h.Played(0x1011F67, false, 0x10, true));
    CHECK(h.Destroyed(0x1011F67, true));
    std::vector<ObjectState> s = h.Take(1100);
    CHECK(s.size() == 1 && s[0].ref == 0x1011F67 && s[0].destroyed && s[0].group == 0x10 && s[0].init &&
        s[0].plays == 1);
    CHECK(h.Take(1200).empty());
    CHECK(h.Destroyed(0x1011F67, true));
    CHECK(h.Take(1300).empty());
    CHECK(h.Destroyed(0x1012345, false));
    s = h.Take(1400);
    CHECK(s.size() == 1 && s[0].ref == 0x1012345 && !s[0].destroyed && s[0].group == kNoAnimGroup);
    CHECK(h.Played(0x1011F67, true, 0x10, true));
    s = h.Take(1500);
    CHECK(s.size() == 1 && s[0].plays == 2);
    CHECK(h.Played(0x1011F67, true, kAnimGroupCount, false));
    CHECK(h.Take(1600).empty());
    s = h.Take(1000 + coop::kObjectResendMs);
    CHECK(s.size() == 2);
    coop::HostObjects full;
    for (uint32_t i = 0; i < coop::kMaxKnownObjects; ++i)
        CHECK(full.Destroyed(0x100000 + i, true));
    CHECK(!full.Destroyed(0x200000, true));
    CHECK(full.Destroyed(0x100000, false));
    h.Clear();
    CHECK(h.Known() == 0);
}

TEST(friend_objects_follow_the_host)
{
    coop::FriendObjects f;
    int model1 = 0, model2 = 0;
    coop::LocalObject here{true, false, &model1};
    auto look = [&](uint32_t) { return here; };
    f.Heard({0x1011F67, true, 0x10, true, 1});
    std::vector<coop::ObjectAction> a = f.Due(look);
    CHECK(a.size() == 1 && a[0].setDestroyed && a[0].destroyed && a[0].play && a[0].group == 0x10 && a[0].init);
    here.destroyed = true;
    f.Heard({0x1011F67, true, 0x10, true, 1});
    CHECK(f.Due(look).empty());
    f.Heard({0x1011F67, true, 0x10, true, 2});
    a = f.Due(look);
    CHECK(a.size() == 1 && a[0].play && !a[0].setDestroyed);
    here.model = &model2;
    a = f.Due(look);
    CHECK(a.size() == 1 && a[0].play);
    here.model = nullptr;
    here.destroyed = false;
    a = f.Due(look);
    CHECK(a.size() == 1 && a[0].setDestroyed && !a[0].play);
    here = {};
    CHECK(f.Due(look).empty());
    coop::FriendObjects g;
    g.Heard({0x1012345, true, kNoAnimGroup, false, 0});
    coop::LocalObject speaker{true, true, &model1};
    CHECK(g.Due([&](uint32_t) { return speaker; }).empty());
    coop::FriendObjects full;
    for (uint32_t i = 0; i < coop::kMaxKnownObjects + 3; ++i)
        full.Heard({0x100000 + i, true});
    CHECK(full.Known() == coop::kMaxKnownObjects);
}

TEST(a_destroyed_flag_our_own_script_sets_back_is_left_to_it)
{
    coop::FriendObjects f;
    int model1 = 0, model2 = 0;
    coop::LocalObject here{true, false, &model1};
    auto look = [&](uint32_t) { return here; };
    auto sets = [&](uint32_t looks) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < looks; ++i)
            for (const coop::ObjectAction& a : f.Due(look))
                n += a.setDestroyed;
        return n;
    };
    f.Heard({0x0E7A16, true});
    for (uint32_t i = 0; i < coop::kDestroyedTries; ++i)
    {
        std::vector<coop::ObjectAction> a = f.Due(look);
        CHECK(a.size() == 1 && a[0].setDestroyed && a[0].destroyed && a[0].again == (i > 0));
        CHECK(a.size() == 1 && a[0].leftToUs == (i == coop::kDestroyedTries - 1));
    }
    // the host's list comes again every 10 s and changes nothing; one more try each so many looks
    f.Heard({0x0E7A16, true});
    CHECK(sets(coop::kDestroyedRetryLooks - 1) == 0);
    CHECK(sets(1) == 1);
    CHECK(sets(coop::kDestroyedRetryLooks * 3) == 3);
    // loaded again, changed by the host, or settled once: tried afresh
    here.model = &model2;
    CHECK(sets(10) == coop::kDestroyedTries);
    here.destroyed = true;
    CHECK(sets(1) == 0);
    here.destroyed = false;
    CHECK(sets(10) == coop::kDestroyedTries);
    here.destroyed = true;
    f.Heard({0x0E7A16, false});
    CHECK(sets(10) == coop::kDestroyedTries);
}

TEST(object_health_and_hit_messages_check_their_numbers)
{
    MsgType t;
    auto states = [](const std::vector<ObjectState>& in, std::vector<ObjectState>& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType type;
        return r.Type(type) && type == MsgType::ObjectStates && Decode(r, out);
    };
    ObjectState speaker{0x1006E9F, false, kNoAnimGroup, false, 0, 37.5f};
    std::vector<ObjectState> out;
    CHECK(states({speaker}, out) && out.size() == 1 && out[0].health == 37.5f);
    speaker.health = 0;
    CHECK(states({speaker}, out) && out[0].health == 0);
    speaker.health = -5;
    CHECK(!states({speaker}, out));
    speaker.health = kMaxObjectHealth * 2;
    CHECK(!states({speaker}, out));
    auto lows = [](const std::vector<ObjectLow>& in, std::vector<ObjectLow>& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType type;
        return r.Type(type) && type == MsgType::ObjectLows && Decode(r, out);
    };
    std::vector<ObjectLow> l;
    CHECK(lows({{0x1006E9F, 12.5f}, {0x1006E94, 0}}, l) && l.size() == 2 && l[0].health == 12.5f && l[1].health == 0);
    CHECK(!lows({}, l));
    CHECK(!lows({{0x1006E9F, -3}}, l));
    CHECK(!lows({{0x1006E9F, kMaxObjectHealth + 1}}, l));
    CHECK(!lows({{0x14, 5}}, l));
    CHECK(!lows({{0xFF001234, 5}}, l));
    std::vector<ObjectLow> many(kMaxObjectLowsPerMessage + 4, ObjectLow{0x1006E9F, 1});
    CHECK(lows(many, l) && l.size() == kMaxObjectLowsPerMessage);
    Writer w(MsgType::ObjectLows);
    w.U8(1);
    w.U32(0x1006E9F);
    uint32_t nan = 0x7FC00000;
    w.Block(&nan, 4);
    Bytes b = w.Take();
    Reader r(b);
    CHECK(r.Type(t) && !Decode(r, l));
}

TEST(host_objects_share_damaged_objects_health)
{
    coop::HostObjects host;
    host.Take(1000);
    CHECK(host.Health(0x1006E9F, 100, 100, false));
    CHECK(host.Known() == 0);
    CHECK(host.Health(0x1006E9F, 60, 100, false));
    std::vector<ObjectState> s = host.Take(1100);
    CHECK(s.size() == 1 && s[0].health == 60 && s[0].group == kNoAnimGroup);
    CHECK(host.Health(0x1006E9F, 60.2f, 100, false));
    CHECK(host.Take(1200).empty());
    CHECK(host.Health(0x1006E9F, 0, 100, true));
    s = host.Take(1300);
    CHECK(s.size() == 1 && s[0].health == 0 && s[0].destroyed);
    CHECK(host.Health(0x1006E9F, 0, 100, true));
    CHECK(host.Take(1350).empty());
    CHECK(host.Health(0x1006E9F, 100, 100, false));
    CHECK(host.Take(1400).size() == 1);
    CHECK(host.Destroyed(0x1006E9F, true));
    s = host.Take(1500);
    CHECK(s.size() == 1 && s[0].destroyed && s[0].health == 100);
}

TEST(friend_objects_follow_damage)
{
    coop::FriendObjects f;
    coop::LocalObject here{true, false, nullptr, 100};
    auto look = [&](uint32_t) { return here; };
    f.Heard({0x1006E9F, false, kNoAnimGroup, false, 0, 60});
    std::vector<coop::ObjectAction> a = f.Due(look);
    CHECK(a.size() == 1 && a[0].damage == 40 && !a[0].play && !a[0].setDestroyed);
    here.health = 60;
    CHECK(f.Due(look).empty());
    here.health = 25;
    CHECK(f.Due(look).empty());
    here.health = 0;
    here.destroyed = true;
    CHECK(f.Due(look).empty());
    f.Heard({0x1006E9F, true, kNoAnimGroup, false, 0, 0});
    CHECK(f.Due(look).empty());
    f.Heard({0x1006E9F, false, kNoAnimGroup, false, 0, 0});
    a = f.Due(look);
    CHECK(a.size() == 1 && a[0].setDestroyed && !a[0].destroyed);
    here.destroyed = false;
    f.Heard({0x1006E9F, false, kNoAnimGroup, false, 0, 60});
    here.health = 60.3f;
    CHECK(f.Due(look).empty());
    here.health = kNoHealth;
    f.Heard({0x1006E96, false, kNoAnimGroup, false, 0, 5});
    for (const coop::ObjectAction& x : f.Due(look))
        CHECK(x.damage == 0);
}

TEST(friend_objects_report_their_copies_going_lower)
{
    coop::FriendObjects f;
    std::vector<net::ObjectLow> l = f.Lows({{0x12649B, 70, 100, 0}}, 1000);
    CHECK(l.size() == 1 && l[0].ref == 0x12649B && l[0].health == 70);
    CHECK(f.Lows({{0x12649B, 70, 100, 0}}, 1300).empty());
    CHECK(f.Lows({{0x12649B, 60, 100, 0}}, 1100).empty());
    l = f.Lows({{0x12649B, 60, 100, 0}}, 1300);
    CHECK(l.size() == 1 && l[0].health == 60);
    f.Heard({0x12649B, false, kNoAnimGroup, false, 0, 60});
    CHECK(f.Lows({{0x12649B, 60, 100, 0}}, 2000).empty());
    f.Heard({0x12649B, false, kNoAnimGroup, false, 0, 50});
    CHECK(f.Lows({{0x12649B, 48.5f, 100, 2}}, 3000).empty());
    l = f.Lows({{0x12649B, 30, 100, 2}}, 3100);
    CHECK(l.size() == 1 && l[0].health == 30);
    CHECK(f.Lows({{0x1006E9F, 100, 100, 0}}, 4000).empty());
    CHECK(f.Lows({{0x1006E9F, -1, 0, 0}}, 4000).empty());
    std::vector<coop::SeenObject> lots;
    for (uint32_t i = 0; i < net::kMaxObjectLowsPerMessage + 5; ++i)
        lots.push_back({0x100000 + i, 10, 100, 0});
    CHECK(f.Lows(lots, 5000).size() == net::kMaxObjectLowsPerMessage);
}

TEST(terminal_use_messages_check_their_ids)
{
    auto decodes = [](const TerminalUse& in, TerminalUse& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::TerminalUse && Decode(r, out);
    };
    TerminalUse in{2, 0x1013B40, 0x1013B32, 0}, out;
    CHECK(decodes(in, out) && out == in);
    in.entry = kMaxTerminalEntries - 1;
    CHECK(decodes(in, out) && out.entry == kMaxTerminalEntries - 1);
    CHECK(!decodes({2, 0x1013B40, 0x1013B32, kMaxTerminalEntries}, out));
    CHECK(!decodes({2, 0, 0x1013B32, 0}, out));
    CHECK(!decodes({2, 0x14, 0x1013B32, 0}, out));
    CHECK(!decodes({2, 0xFF000801, 0x1013B32, 0}, out));
    CHECK(!decodes({2, 0x1013B40, 0, 0}, out));
    CHECK(!decodes({2, 0x1013B40, 0xFF000802, 0}, out));
    CHECK(!decodes({static_cast<uint8_t>(kMaxPlayerId + 1), 0x1013B40, 0x1013B32, 0}, out));
    Bytes b = Encode(TerminalUse{2, 0x1013B40, 0x1013B32, 1});
    b.pop_back();
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
    Bytes extra = Encode(TerminalUse{2, 0x1013B40, 0x1013B32, 1});
    extra.push_back(0);
    Reader re(extra);
    CHECK(re.Type(t) && !Decode(re, out));
}

TEST(activator_use_messages_check_their_ids)
{
    auto decodes = [](const ActivatorUse& in, ActivatorUse& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::ActivatorUse && Decode(r, out);
    };
    ActivatorUse in{1, 0x1011F67}, out;
    CHECK(decodes(in, out) && out == in);
    CHECK(!decodes({1, 0}, out));
    CHECK(!decodes({1, 0x14}, out));
    CHECK(!decodes({1, 0xFF000801}, out));
    CHECK(!decodes({static_cast<uint8_t>(kMaxPlayerId + 1), 0x1011F67}, out));
    Bytes b = Encode(ActivatorUse{1, 0x1011F67});
    b.pop_back();
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
    Bytes extra = Encode(ActivatorUse{1, 0x1011F67});
    extra.push_back(0);
    Reader re(extra);
    CHECK(re.Type(t) && !Decode(re, out));
}

TEST(quest_command_messages_check_their_values)
{
    auto decodes = [](const QuestCommand& in, QuestCommand& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::QuestCommand && Decode(r, out);
    };
    using K = QuestCommandKind;
    QuestCommand out;
    QuestCommand done{K::CompleteObjective, 0x000F8892, 30, 1};
    CHECK(decodes(done, out) && out == done);
    QuestCommand stage{K::SetStage, 0x000F8892, 40, 0};
    CHECK(decodes(stage, out) && out == stage);
    QuestCommand shown{K::ShowObjective, 0x000F8892, 30, 0};
    CHECK(decodes(shown, out) && out == shown);
    QuestCommand complete{K::CompleteQuest, 0x000F8892, 0, 0};
    CHECK(decodes(complete, out) && out == complete);
    QuestCommand fromScript{K::SetStage, 0x000F8892, 40, 0, 0x0010A1B2, 0x0016C3D4};
    CHECK(decodes(fromScript, out) && out == fromScript && out.script == 0x0010A1B2 && out.source == 0x0016C3D4);
    QuestCommand used{K::SetStage, 0x000F8892, 40, 0, 0x0010A1B2, 0x0016C3D4, 1};
    CHECK(decodes(used, out) && out == used && out.onActivate == 1 && !(out == fromScript));
    CHECK(!decodes({K::SetStage, 0x000F8892, 40, 0, 0x0010A1B2, 0x0016C3D4, 2}, out));
    CHECK(!decodes({K::SetStage, 0x000F8892, 40, 0, 0xFF000801, 0}, out));
    CHECK(!decodes({K::SetStage, 0, 40, 0}, out));
    CHECK(!decodes({K::SetStage, 0xFF000801, 40, 0}, out));
    CHECK(!decodes({K::SetStage, 0x000F8892, 256, 0}, out));
    CHECK(!decodes({K::SetStage, 0x000F8892, 40, 1}, out));
    CHECK(!decodes({K::CompleteObjective, 0x000F8892, kMaxObjectiveIndex + 1, 1}, out));
    CHECK(!decodes({K::CompleteObjective, 0x000F8892, 30, 2}, out));
    CHECK(!decodes({K::CompleteQuest, 0x000F8892, 1, 0}, out));
    CHECK(!decodes({static_cast<K>(4), 0x000F8892, 0, 0}, out));
    Bytes b = Encode(done);
    b.pop_back();
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
    Bytes extra = Encode(done);
    extra.push_back(0);
    Reader re(extra);
    CHECK(re.Type(t) && !Decode(re, out));
}

TEST(script_blocks_are_read_from_compiled_scripts)
{
    std::vector<uint8_t> onActivate = {0x1D, 0x00, 0x02, 0x00, 0xAA, 0xBB, 0x10, 0x00, 0x06, 0x00, 0x02, 0x00, 1,
        2, 3, 4, 0x1C, 0x00, 0x01, 0x00, 0x0D, 0x10, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00};
    CHECK(coop::ScriptHasBlock(onActivate.data(), onActivate.size(), coop::kBlockOnActivate));
    CHECK(!coop::ScriptHasBlock(onActivate.data(), onActivate.size(), 3));
    std::vector<uint8_t> onAdd = onActivate;
    onAdd[10] = 0x03;
    CHECK(!coop::ScriptHasBlock(onAdd.data(), onAdd.size(), coop::kBlockOnActivate));
    std::vector<uint8_t> cut(onActivate.begin(), onActivate.end() - 1);
    CHECK(!coop::ScriptHasBlock(cut.data(), cut.size(), coop::kBlockOnActivate));
    std::vector<uint8_t> tooLong = onActivate;
    tooLong[8] = 0x40;
    CHECK(!coop::ScriptHasBlock(tooLong.data(), tooLong.size(), coop::kBlockOnActivate));
    CHECK(!coop::ScriptHasBlock(nullptr, 0, coop::kBlockOnActivate));
}

TEST(the_host_decides_who_is_hurt_and_dies)
{
    coop::HostNpcFacts f;
    f.hostRuns = f.companion = true;
    CHECK(coop::HurtHere(f) && coop::DeathEventNow(f));   // the host's own game
    f.friendGame = true;
    CHECK(!coop::HurtHere(f) && !coop::DeathEventNow(f));
    f.byOurPlayer = true;   // the host ignores our hits on companions
    CHECK(!coop::HurtHere(f));
    f.companion = false;   // any other NPC: our hit shows at once, its scripts wait for the host
    CHECK(coop::HurtHere(f) && !coop::DeathEventNow(f));
    f.byOurPlayer = false;
    CHECK(!coop::HurtHere(f));
    f.modsOwn = true;
    CHECK(coop::HurtHere(f) && !coop::DeathEventNow(f));
    f.modsOwn = false;
    f.deadOnHost = true;
    CHECK(coop::HurtHere(f) && coop::DeathEventNow(f));
    f.deadOnHost = f.hostRuns = false;   // made or loaded in our game alone
    CHECK(coop::HurtHere(f) && coop::DeathEventNow(f));
    f.companion = true;   // a companion the host doesn't share just now
    CHECK(!coop::HurtHere(f) && !coop::DeathEventNow(f));
}

TEST(which_block_of_a_script_runs)
{
    std::vector<uint8_t> two = {0x1D, 0x00, 0x00, 0x00,
        0x10, 0x00, 0x06, 0x00, 0x0A, 0x00, 1, 2, 3, 4,      // 4: Begin OnDeath
        0x1C, 0x00, 0x01, 0x00, 0x39, 0x10, 0x01, 0x00, 9,   // 14: on a reference, a command
        0x11, 0x00, 0x00, 0x00,                              // 23: End
        0x10, 0x00, 0x06, 0x00, 0x02, 0x00, 1, 2, 3, 4,      // 27: Begin OnActivate
        0x39, 0x10, 0x01, 0x00, 9,                           // 37: a command
        0x11, 0x00, 0x00, 0x00};                             // 42: End
    auto at = [&](size_t offset) { return coop::ScriptBlockAt(two.data(), two.size(), offset); };
    CHECK(at(22) == 0x0A);
    CHECK(at(41) == coop::kBlockOnActivate);
    CHECK(at(2) == -1 && at(24) == -1 && at(two.size()) == -1);
    CHECK(coop::ScriptBlockAt(nullptr, 0, 0) == -1);
}

TEST(a_triggers_script_names_the_quests_it_asks_for)
{
    // two blocks, on entering (26) and leaving (27) a trigger; the first asks GetQuestRunning <form 16>, twice, and
    // GetQuestCompleted <form 3>
    std::vector<uint8_t> asks = {'X', 0x38, 0x10, 5, 0, 1, 0, 'r', 16, 0, 'X', 0x38, 0x10, 5, 0, 1, 0, 'r', 16, 0,
        'X', 0x22, 0x12, 5, 0, 1, 0, 'r', 3, 0};
    std::vector<uint8_t> code = {0x1D, 0, 0, 0, 0x10, 0, 6, 0, 26, 0, 0, 0, 0, 0, 0x16, 0,
        static_cast<uint8_t>(asks.size()), 0};
    code.insert(code.end(), asks.begin(), asks.end());
    std::vector<uint8_t> enterOnly = code;
    std::vector<uint8_t> leave = {0x11, 0, 0, 0, 0x10, 0, 6, 0, 27, 0, 0, 0, 0, 0, 0x11, 0, 0, 0};
    code.insert(code.end(), leave.begin(), leave.end());
    CHECK((coop::TriggerQuestTests(code.data(), code.size()) == std::vector<uint16_t>{16, 3}));
    CHECK(coop::TriggerQuestTests(enterOnly.data(), enterOnly.size()).empty());
    CHECK(coop::TriggerQuestTests(nullptr, 0).empty());
    CHECK(coop::IsAreaScript(code.data(), code.size()) && !coop::IsAreaScript(enterOnly.data(), enterOnly.size()));
    CHECK(!coop::IsAreaScript(nullptr, 0));
    code[18 + 7] = 'G';   // the first asks for a global instead: the second still names form 16
    CHECK((coop::TriggerQuestTests(code.data(), code.size()) == std::vector<uint16_t>{16, 3}));
}

TEST(a_script_names_the_quest_variables_it_sets_for_a_player)
{
    using coop::PlayerSet;
    // a block: its kind, the length of its code, and "player" as form <who> (0: for anyone)
    auto begin = [](std::vector<uint8_t>& code, uint8_t kind, uint8_t who) {
        std::vector<uint8_t> b = {0x10, 0, static_cast<uint8_t>(who ? 11 : 8), 0, kind, 0, 0, 0, 0, 0,
            static_cast<uint8_t>(who ? 1 : 0), 0};
        if (who)
            b.insert(b.end(), {'r', who, 0});
        code.insert(code.end(), b.begin(), b.end());
    };
    // set <quest>.<var> to <expression>
    auto set = [](std::vector<uint8_t>& code, uint8_t quest, uint8_t var, std::vector<uint8_t> to) {
        code.insert(code.end(), {0x15, 0, static_cast<uint8_t>(8 + to.size()), 0, 'r', quest, 0, 's', var, 0,
            static_cast<uint8_t>(to.size()), 0});
        code.insert(code.end(), to.begin(), to.end());
    };
    auto end = [](std::vector<uint8_t>& code) { code.insert(code.end(), {0x11, 0, 0, 0}); };
    auto read = [](const std::vector<uint8_t>& code) { return coop::SetsByPlayer(code.data(), code.size()); };

    std::vector<uint8_t> code = {0x1D, 0, 0, 0};
    begin(code, 3, 1);   // OnAdd player
    set(code, 2, 7, {' ', 'r', 2, 0, 's', 7, 0, ' ', '1', ' ', '+'});   // counts
    set(code, 2, 8, {' ', '1'});
    end(code);
    begin(code, 0, 0);   // GameMode: not in answer to anyone
    set(code, 2, 9, {' ', '1'});
    end(code);
    CHECK((read(code) == std::vector<PlayerSet>{{2, 7, 1, false, true}, {2, 8, 1, false, false}}));

    std::vector<uint8_t> area = {0x1D, 0, 0, 0};
    begin(area, 26, 0);   // OnTriggerEnter, anyone
    set(area, 3, 4, {' ', '1'});
    set(area, 3, 5, {' ', '1'});
    end(area);
    begin(area, 27, 0);   // and on leaving, one of the two is set back: where the player is
    set(area, 3, 4, {' ', '0'});
    end(area);
    CHECK((read(area) == std::vector<PlayerSet>{{3, 5, 0, true, false}}));

    std::vector<uint8_t> global = {0x1D, 0, 0, 0};
    begin(global, 26, 1);
    global.insert(global.end(), {0x15, 0, 7, 0, 'G', 4, 0, 2, 0, ' ', '1'});   // set a global to 1
    global.insert(global.end(), {0x15, 0, 12, 0, 'G', 5, 0, 7, 0, ' ', 'G', 5, 0, ' ', '1', '+'});   // counts
    end(global);
    CHECK((read(global) == std::vector<PlayerSet>{{4, 0, 1, true, false}, {5, 0, 1, true, true}}));
    CHECK(coop::IsClockGlobal(0x38) && !coop::IsClockGlobal(0x0010C5B4));

    area.pop_back();
    CHECK(read(area).empty());   // broken off
    CHECK(coop::SetsByPlayer(nullptr, 0).empty());
}

TEST(what_a_friend_did_counts_once)
{
    CHECK(!coop::AlreadyDone(0, 0, false, false));   // nothing to know it by: it counts each time, as in the game
    CHECK(!coop::AlreadyDone(1, 0, false, false));
    CHECK(coop::AlreadyDone(1, 1, false, false));    // our own "do once" is set
    CHECK(!coop::AlreadyDone(3, 2, false, false));
    CHECK(!coop::AlreadyDone(0, 0, true, false));
    CHECK(coop::AlreadyDone(0, 0, true, true));      // it took itself away, here too

    std::vector<std::string> order = {"FalloutNV.esm", "DeadMoney.esm"};
    CHECK(coop::TakesFriendProgress(0x0011A9F1, order, {}));    // snow globes
    CHECK(coop::TakesFriendProgress(0x0015BB01, order, {}));    // the ending
    CHECK(!coop::TakesFriendProgress(0x001411A8, order, {}));   // a disguise's reputations
    CHECK(!coop::TakesFriendProgress(0x0011F8A2, order, {}));   // the Strip's passers-by
    CHECK(!coop::TakesFriendProgress(0x01005DCB, order, {}) && coop::TakesFriendProgress(0x00005DCB, order, {}));
    CHECK(!coop::TakesFriendProgress(0x05000001, order, {}));

    net::QuestProgress p, got;
    p.script = 0x169538;
    p.vars = {{0x11A9F1, 7, 0x3FF0000000000000ull}};
    p.ref = 0x1234;
    p.gone = true;
    p.was = {{0x10C5B4, 0, 0}};
    p.own = {{0x1234, 1, 5}};
    Bytes b = Encode(p);
    Reader r(b);
    MsgType type;
    CHECK(r.Type(type) && type == MsgType::QuestProgress && Decode(r, got));
    CHECK(got.script == p.script && got.ref == p.ref && got.gone && got.vars == p.vars && got.was == p.was && got.own == p.own);
    p.vars.clear();
    b = Encode(p);
    Reader none(b);
    CHECK(none.Type(type) && !Decode(none, got));
}

TEST(a_friends_visit_doesnt_mark_a_scene_done)
{
    std::vector<std::string> order = {"FalloutNV.esm", "LonesomeRoad.esm", "DeadMoney.esm", "HonestHearts.esm",
        "OldWorldBlues.esm"};
    static const uint32_t kWait[] = {
        0x0017B773, 0x001790F7, 0x00173F94, 0x00171B96, 0x0016AEF3, 0x0016AD04, 0x0016A93D, 0x0016A93C, 0x00169E13,
        0x001690B2, 0x0016475C, 0x00163C1B, 0x001630CC, 0x001628F4, 0x001628F2, 0x001628F1, 0x00161E53, 0x001618C4,
        0x0016007A, 0x0015D849, 0x0015B7A6, 0x0015977F, 0x00158351, 0x00157EF1, 0x001579A1, 0x00157375, 0x00154239,
        0x001541E3, 0x0015356A, 0x00151E3B, 0x00148A31, 0x001483FA, 0x00147347, 0x00147345, 0x00145EB9, 0x00144EB4,
        0x00142A7D, 0x00140C95, 0x00140C94, 0x0013D488, 0x0013A354, 0x001382A0, 0x00135B40, 0x00134FEB, 0x00134FE9,
        0x00134FD9, 0x00134FD8, 0x00134FD7, 0x001347D0, 0x001347CF, 0x00133F26, 0x00133074, 0x00131F99, 0x001299A8,
        0x0012937C, 0x0011E65E, 0x00119786, 0x00119505, 0x0010521F, 0x000FF57B, 0x000FD11A, 0x000FB4DE, 0x000FB4DD,
        0x000F8291, 0x000F6271, 0x000E8D17, 0x000E88BA, 0x000E88B7, 0x000E27E0, 0x000D7F5F, 0x0006919D, 0x02012669,
        0x0200F226, 0x0200C736, 0x0200130E, 0x03011176, 0x03010A17, 0x0300F30B, 0x0300DD6A, 0x0300A7CC, 0x04013647,
        0x04013640, 0x0401363D, 0x040038C8, 0x0100DBF2, 0x0100CD49, 0x01009714, 0x01009713, 0x01009712, 0x01009710,
        0x0100970E, 0x01009235, 0x010087E5, 0x010086BD, 0x01003E27,
    };
    CHECK(sizeof(kWait) / sizeof(kWait[0]) == 95);
    for (uint32_t script : kWait)
        CHECK(coop::WaitsForHost(script, order));
    CHECK(!coop::WaitsForHost(0x02142A7D, order) && !coop::WaitsForHost(0x0000130E, order));   // another file's
    CHECK(!coop::WaitsForHost(0x05142A7D, order));
    // these do all they do by what they note, or only to whoever is there
    static const uint32_t kCount[] = {
        0x00169538,   // snow globes
        0x001295AA,   // Camp Forlorn Hope's mess hall
        0x001190A3,   // Benny is seen
        0x0011750A,   // the Platinum Chip
        0x0016768B,   // Kimball's visit begins
        0x0012B03C,   // a disguise is put on
        0x0200ED54,   // the starlet's tapes
        0x0100BBE8,   // ED-E's upgrades
    };
    for (uint32_t script : kCount)
        CHECK(!coop::WaitsForHost(script, order));
}

TEST(a_friends_surgery_on_caesar_counts_in_the_hosts_game)
{
    using namespace coop;
    auto stage = [](uint32_t script, uint32_t number) { return SurgeryOf(script, kSurgeryQuest, true, false, number); };
    CHECK(stage(kSurgeryMachineScript, 105) == Surgery::Cured && stage(kCaesarScript, 100) == Surgery::Cured);
    CHECK(stage(kSurgeryMachineScript, 130) == Surgery::KilledByMachine && stage(kCaesarScript, 101) == Surgery::Killed);
    CHECK(stage(kSurgeryMachineScript, 100) == Surgery::None && stage(kCaesarScript, 255) == Surgery::None);
    CHECK(SurgeryOf(kSurgeryMachineScript, kSurgeryQuest, false, true, 30) == Surgery::Repaired);
    CHECK(SurgeryOf(kSurgeryMachineScript, kSurgeryQuest, false, true, 35) == Surgery::None);
    CHECK(SurgeryOf(kSurgeryMachineScript, 0x000F43DD, true, false, 105) == Surgery::None);
    CHECK(SurgeryOf(0x00154239, kSurgeryQuest, true, false, 105) == Surgery::None);
    CHECK(IsSurgeryAnswer(kCaesarScript, kSurgeryQuest, true, 100));
    CHECK(!IsSurgeryAnswer(kCaesarScript, kSurgeryQuest, true, 255));   // attacked: the host's game says that itself
}

TEST(the_boat_to_the_fort_takes_whoever_asked_for_it)
{
    coop::FortBoat boat;
    CHECK(boat.Player() == 0);
    boat.Taken(2, 67987, -91786);   // the friend at the cove, wherever the host is
    CHECK(boat.Player() == 2 && boat.FromCove());
    CHECK(boat.GoesAlong(coop::FortBoat::kFerryman, 0));
    CHECK(boat.GoesAlong(0x00096BEE, 2) && !boat.GoesAlong(0x00096BEE, 0) && !boat.GoesAlong(0x00096BEE, 1));
    boat.Taken(0, 95948, 38349);    // the host at the Fort's gate
    CHECK(boat.Player() == 0 && !boat.FromCove());
    CHECK(boat.GoesAlong(0x00096BEE, 0) && !boat.GoesAlong(0x00096BEE, 2));
    CHECK(coop::FortBoat::IsEnd(0x00129539) && coop::FortBoat::IsEnd(0x00139B67) && !coop::FortBoat::IsEnd(0x14));
    constexpr auto fort = coop::FortBoat::SpotOf(coop::FortBoat::kFortEnd), cove = coop::FortBoat::SpotOf(coop::FortBoat::kCoveEnd);
    CHECK(fort.space == 0x000DA726 && fort.x == 95607 && cove.space == 0x000DA726 && cove.x == 67946);
}

TEST(the_host_runs_the_areas_a_friend_steps_into)
{
    std::vector<std::string> order = {"FalloutNV.esm", "LonesomeRoad.esm", "DeadMoney.esm", "HonestHearts.esm",
        "OldWorldBlues.esm"};
    static const uint32_t kRun[] = {
        0x0017B589, 0x00177740, 0x0014F0EE, 0x00158641, 0x00157F0B, 0x00157EF4, 0x001554E9, 0x00161F0A, 0x0014F083,
        0x0014E94F, 0x0014E94E, 0x0014E94B, 0x0014C655, 0x0014AE23, 0x0014AE20, 0x0013B152, 0x00148088, 0x00148086,
        0x0014807E, 0x00140C96, 0x00141148, 0x00154239, 0x0013A354, 0x00137A77, 0x001377A0, 0x0013779F, 0x00133F29, 0x00133F26,
        0x00133074, 0x00131F99, 0x00117E77, 0x0011C0BA, 0x00116F13, 0x000E27E0, 0x000A418D, 0x000A4190, 0x0014F0EF,
        0x001298AD, 0x000D7F5F, 0x000FDA84, 0x000FF57B, 0x00174774, 0x0016AD04, 0x00171B96, 0x0010521F, 0x00144EB4,
        0x00148A31, 0x0013BF55, 0x0006919D, 0x000F8291, 0x000F6271, 0x000FD11A, 0x00173F94, 0x001735C1, 0x00176267,
        0x00151E7F, 0x001618C4, 0x001628F4, 0x001790F7, 0x00127467, 0x0012084E, 0x00158351, 0x000E8D17, 0x0015EECA,
        0x001330F9, 0x001330F6, 0x03010A17, 0x0300F8D3, 0x0300DA45, 0x0300B754, 0x0300B6A1, 0x0300B3D7, 0x0300B3D6,
        0x03009ECB, 0x030099CE, 0x0300A361, 0x030095E6, 0x0300F30B, 0x02012669, 0x0200C736, 0x02013A7A, 0x02013A79,
        0x04012D5D, 0x0400F083, 0x0100DDD3, 0x0100D911, 0x0100B64B, 0x0100B6AF, 0x0100DC6A, 0x0100DC45, 0x01009380,
        0x01008997, 0x01008C0A, 0x0100D781, 0x0100D782, 0x0100E109, 0x01003E27, 0x010086BD, 0x0100A90C, 0x01008950,
        0x0100C830,
    };
    CHECK(sizeof(kRun) / sizeof(kRun[0]) == 101);
    for (uint32_t script : kRun)
        CHECK(coop::RunsForFriend(script, order));
    CHECK(!coop::RunsForFriend(0x02131F99, order) && !coop::RunsForFriend(0x05131F99, order));   // another file's
    // these would happen to the host's player, wherever that is, or follow where one player stands
    static const uint32_t kNot[] = {
        0x00142A7D,   // the Legate's gate
        0x00140C95,   // General Oliver
        0x001251C0,   // guard duty at the Silver Rush
        0x000E88BA,   // Vault 11's chair
        0x00174F37,   // Camp McCarran's north half
        0x0200130E,   // the Sierra Madre's fountain
        0x0200ADBB,   // knocked out in the casino's lobby
        0x0300A7CC,   // the arrival in Zion
        0x01009235,   // Ulysses' slides
        0x00169538,   // snow globes
    };
    for (uint32_t script : kNot)
        CHECK(!coop::RunsForFriend(script, order));
}

TEST(people_who_leave_once_nobody_sees_it)
{
    const std::vector<std::string> order = {"FalloutNV.esm", "DeadMoney.esm"};
    for (uint32_t script : {0x0015D791u, 0x00165AF1u, 0x0017B77Cu})
        CHECK(coop::WaitsTillAllAreAway(script, order));
    CHECK(!coop::WaitsTillAllAreAway(0x0115D791, order) && !coop::WaitsTillAllAreAway(0x0015D791, {}));
    CHECK(!coop::WaitsTillAllAreAway(0x001629AA, order));   // Victor
}

TEST(area_step_messages_check_their_ids)
{
    auto decodes = [](const AreaStep& in, AreaStep& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::AreaStep && Decode(r, out);
    };
    AreaStep out;
    AreaStep in{0x00131F98, 0x00131F99, true}, away{0x00131F98, 0x00131F99, false};
    CHECK(decodes(in, out) && out == in);
    CHECK(decodes(away, out) && out == away);
    CHECK(!decodes({0, 0x00131F99, true}, out));
    CHECK(!decodes({0x14, 0x00131F99, true}, out));
    CHECK(!decodes({0xFF000801, 0x00131F99, true}, out));
    CHECK(!decodes({0x00131F98, 0, true}, out));
    CHECK(!decodes({0x00131F98, 0xFF000801, true}, out));
    Bytes b = Encode(in);
    b.pop_back();
    Reader r(b);
    MsgType t;
    CHECK(r.Type(t) && !Decode(r, out));
}

TEST(a_friends_scripts_quest_commands_go_to_the_host)
{
    using coop::QuestCommandHere;
    coop::QuestCommandFacts f;
    f.friendGame = f.hostQuest = true;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::ToHost);
    f.sentAsUse = true;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::NotHere);
    f.sentAsUse = false;
    f.replaying = true;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::NotHere);
    f.replaying = false;
    f.hostNpcs = true;   // a script on an NPC the host runs: the host's copy of it decides
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::NotHere);
    f.onActivate = true;   // our player used that NPC, which only happens here
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::ToHost);
    f.hostNpcs = f.onActivate = false;
    f.hostQuest = false;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::AsUsual);
    f.hostQuest = true;
    f.oursOrLine = true;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::AsUsual);
    f.oursOrLine = false;
    f.friendGame = false;
    CHECK(coop::ForQuestCommand(f) == QuestCommandHere::AsUsual);
}

TEST(the_host_checks_a_friends_quest_command)
{
    coop::QuestCommandCheck c;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);   // the console: no script of the game's
    c.scriptHere = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);
    c.scriptNamesQuest = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);   // no such stage
    c.partOfQuest = true;
    CHECK(coop::RefuseQuestCommand(c) == nullptr);   // an item's or effect's script: nothing placed to be near
    c.placedSource = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);
    c.sourceHere = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);
    c.sourceRunsScript = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);   // the friend isn't near it
    c.nearby = true;
    CHECK(coop::RefuseQuestCommand(c) == nullptr);
    c.hostNpcs = true;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);
    c.hostNpcs = false;
    c.scriptNamesQuest = false;
    CHECK(coop::RefuseQuestCommand(c) != nullptr);
}

TEST(the_host_decides_a_friends_lock)
{
    using coop::LockVerdict;
    using net::LockHow;
    coop::LockFacts f;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::NotHere);
    f.here = f.nearby = true;
    f.locked = 1;
    f.tier = 2;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::Open);
    CHECK(coop::DecideLock(f, LockHow::Hacked) == LockVerdict::WrongKind);
    CHECK(coop::DecideLock(f, LockHow::Key) == LockVerdict::NeedsKey);
    f.hasKey = true;
    CHECK(coop::DecideLock(f, LockHow::Key) == LockVerdict::Open);
    f.tier = 5;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::NeedsKey);
    f.tier = 2;
    f.locked = 2;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::NeedsKey);
    CHECK(coop::DecideLock(f, LockHow::Key) == LockVerdict::Open);
    f.locked = 0;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::NotLocked);
    f.locked = 1;
    f.nearby = false;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::TooFar);
    f.nearby = f.terminal = true;
    CHECK(coop::DecideLock(f, LockHow::Hacked) == LockVerdict::Open);
    f.locked = 2;   // what the game says of a locked terminal
    CHECK(coop::DecideLock(f, LockHow::Hacked) == LockVerdict::Open);
    f.tier = 5;
    CHECK(coop::DecideLock(f, LockHow::Hacked) == LockVerdict::NeedsKey);
    f.tier = 2;
    CHECK(coop::DecideLock(f, LockHow::Picked) == LockVerdict::WrongKind);
}

TEST(an_owned_lock_a_friend_opened_costs_what_the_game_charges)
{
    using net::LockHow;
    coop::OwnedLockFacts f;
    f.stealingKarma = -5;
    coop::OwnedLockOutcome o = coop::DecideOwnedLock(f, LockHow::Picked);
    CHECK(o.karma == 0 && !o.crime && !o.attack);
    f.owned = true;
    o = coop::DecideOwnedLock(f, LockHow::Picked);
    CHECK(o.karma == -5 && !o.crime && !o.attack);
    o = coop::DecideOwnedLock(f, LockHow::Hacked);   // the hacking screen costs no karma
    CHECK(o.karma == 0 && !o.crime);
    o = coop::DecideOwnedLock(f, LockHow::Key);
    CHECK(o.karma == 0 && !o.crime);
    f.ownerEvil = true;
    CHECK(coop::DecideOwnedLock(f, LockHow::Picked).karma == 0);
    f.ownerEvil = false;
    f.seen = true;
    o = coop::DecideOwnedLock(f, LockHow::Picked);
    CHECK(o.karma == -5 && o.crime && !o.attack);
    o = coop::DecideOwnedLock(f, LockHow::Hacked);
    CHECK(o.karma == 0 && o.crime && !o.attack);
    f.caughtToday = true;
    o = coop::DecideOwnedLock(f, LockHow::Picked);
    CHECK(o.crime && o.attack);
    f.seen = false;
    CHECK(!coop::DecideOwnedLock(f, LockHow::Picked).attack);
}

TEST(the_host_decides_a_friends_door_use)
{
    using coop::DoorUseVerdict;
    coop::DoorUseFacts f;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Refused);
    f.here = f.nearby = true;
    f.wantOpen = true;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Apply);
    f.openHere = true;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Nothing);
    f.openHere = false;
    f.lockedHere = f.wantLocked = true;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Refused);   // locked here: stays shut
    f.wantLocked = false;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Refused);   // unlocked with nothing the host accepted
    f.lockedHere = false;
    f.wantLocked = true;
    f.wantOpen = false;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Refused);   // only the host's game locks doors
    f.wantLocked = false;
    f.wantOpen = true;
    f.nearby = false;
    CHECK(coop::DecideDoorUse(f).verdict == DoorUseVerdict::Refused);
}

TEST(a_friends_lock_watch_tells_picks_hacks_and_keys_apart)
{
    coop::LockWatch w;
    net::LockAction a;
    uint32_t now = 1000;
    CHECK(!w.Look(now, false, true, a));
    w.Used(0x1062AC, false, false, now);
    CHECK(!w.Look(now += 100, true, false, a));
    CHECK(w.Look(now += 100, true, true, a) && a.ref == 0x1062AC && a.how == net::LockHow::Picked);
    CHECK(!w.Watching());

    w.Used(0x2000AA, true, false, now);
    CHECK(!w.Look(now += 100, true, false, a));
    CHECK(!w.Look(now += 100, false, false, a));   // the screen closed: the hack didn't open it
    CHECK(w.Watching());
    CHECK(w.Look(now += 100, false, true, a) && a.how == net::LockHow::Hacked);   // seen up since the use

    w.Used(0x1062AC, false, true, now);
    CHECK(w.Look(now += 16, false, true, a) && a.how == net::LockHow::Key);

    w.Used(0x1062AC, false, false, now);   // opened with no screen and no key (a script): not ours to tell
    CHECK(!w.Look(now += 16, false, true, a));

    w.Used(0x1062AC, false, false, now);
    CHECK(!w.Look(now += coop::kLockWatchMs, false, false, a));
    CHECK(!w.Watching());
}

TEST(a_friends_picked_pocket_costs_what_the_hosts_would)
{
    coop::PickpocketFacts f;
    f.stealingKarma = -5;
    coop::PickpocketOutcome out = coop::DecidePickpocket(f);
    CHECK(out.karma == -5 && !out.crime && !out.warn && !out.attack);
    f.caught = true;
    out = coop::DecidePickpocket(f);
    CHECK(out.karma == -5 && out.crime && out.warn && !out.attack);
    f.caughtToday = true;
    f.victimEvil = true;
    out = coop::DecidePickpocket(f);
    CHECK(out.karma == 0 && out.crime && !out.warn && out.attack);
}

TEST(picked_pockets_round_trip_and_checks)
{
    auto decodes = [](Bytes b, Pickpocket& out) {
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::Pickpocket && Decode(r, out);
    };
    Pickpocket out, caught{0, 0x116841, true};
    CHECK(decodes(Encode(caught), out) && out == caught);
    Pickpocket planted{0, 0x116841, false, 0x4330};
    CHECK(decodes(Encode(planted), out) && out == planted);
    CHECK(!decodes(Encode(Pickpocket{0, 0, true}), out));
    CHECK(!decodes(Encode(Pickpocket{0, 0x116841, true, 0x4330}), out));
    Bytes odd = Encode(caught);
    odd[odd.size() - 5] = 2;
    CHECK(!decodes(odd, out));
    odd[odd.size() - 5] = 1;
    odd.push_back(0);
    CHECK(!decodes(odd, out));
}

TEST(lock_actions_round_trip_and_checks)
{
    auto decodes = [](const LockAction& in, LockAction& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::LockAction && Decode(r, out);
    };
    LockAction out;
    LockAction picked{0, 0x1062AC, LockHow::Picked};
    CHECK(decodes(picked, out) && out == picked);
    LockAction hacked{0, 0x15EFB7, LockHow::Hacked};
    CHECK(decodes(hacked, out) && out == hacked);
    CHECK(!decodes({0, 0, LockHow::Key}, out));
    CHECK(!decodes({0, 0xFF000801, LockHow::Key}, out));
    CHECK(!decodes({0, 0x1062AC, static_cast<LockHow>(0)}, out));
    CHECK(!decodes({0, 0x1062AC, static_cast<LockHow>(4)}, out));
    Bytes extra = Encode(picked);
    extra.push_back(0);
    Reader re(extra);
    MsgType t;
    CHECK(re.Type(t) && !Decode(re, out));
}

TEST(quest_commands_are_limited_and_not_repeated)
{
    coop::QuestCommandGate gate;
    for (uint32_t i = 0; i < coop::QuestCommandGate::kPerSecond; ++i)
        CHECK(gate.Take(1, 1000 + i));
    CHECK(!gate.Take(1, 1500));
    CHECK(gate.Take(2, 1500));
    CHECK(gate.Take(1, 2001));
    CHECK(!gate.Take(9, 2001));
    coop::RecentQuestCommands sent;
    CHECK(sent.ShouldSend(2, 0x000F8892, 30, 1, 1000));
    CHECK(!sent.ShouldSend(2, 0x000F8892, 30, 1, 1000 + coop::RecentQuestCommands::kMs - 1));
    CHECK(sent.ShouldSend(2, 0x000F8892, 30, 0, 1500));
    CHECK(sent.ShouldSend(0, 0x000F8892, 40, 0, 1500));
    CHECK(sent.ShouldSend(2, 0x000F8892, 30, 1, 1000 + coop::RecentQuestCommands::kMs));
    for (uint32_t i = 0; i < coop::RecentQuestCommands::kKept; ++i)
        sent.ShouldSend(1, 0x00100000 + i, 0, 1, 20000);
    CHECK(sent.ShouldSend(2, 0x000F8892, 30, 1, 20001));
}

TEST(box_answer_messages_check_their_values)
{
    auto decodes = [](const BoxAnswer& in, BoxAnswer& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::BoxAnswer && Decode(r, out);
    };
    BoxAnswer in, out;
    in.ref = 0x000ACDA3;
    in.script = 0x000ACD53;
    in.button = 1;
    CHECK(decodes(in, out) && out.own.empty() && out.facts.empty() && out.commands.empty() && out.button == 1);
    in.own = {{in.ref, 2, 0x4008000000000000}, {in.ref, 7, 0x0010A1B2}};
    in.facts = {{0, 35, 60}, {2, 0x00013CA9, 3}};
    in.commands = {{QuestCommandKind::SetStage, 0x000F8892, 40, 0, in.script, in.ref, 1}};
    CHECK(decodes(in, out) && out.ref == in.ref && out.script == in.script && out.own == in.own &&
        out.facts == in.facts && out.commands == in.commands);
    Bytes whole = Encode(in);
    for (size_t cut = 1; cut < whole.size(); ++cut)
    {
        Reader r(whole.data(), cut);
        MsgType t;
        CHECK(!r.Type(t) || !Decode(r, out));
    }
    auto refused = [&](auto change) {
        BoxAnswer bad = in;
        change(bad);
        return !decodes(bad, out);
    };
    CHECK(refused([](BoxAnswer& b) { b.ref = 0xFF000801; }));
    CHECK(refused([](BoxAnswer& b) { b.script = 0; }));
    CHECK(refused([](BoxAnswer& b) { b.button = kMaxBoxButton + 1; }));
    CHECK(refused([](BoxAnswer& b) { b.own[0].var = 0; }));
    CHECK(refused([](BoxAnswer& b) { b.facts[0].what = kPlayerQuestions; }));
    CHECK(refused([](BoxAnswer& b) { b.facts[0].value = std::numeric_limits<double>::quiet_NaN(); }));
    CHECK(refused([](BoxAnswer& b) { b.commands[0].number = 256; }));
}

TEST(a_script_that_reads_a_button_is_known_by_its_code)
{
    const uint8_t with[] = {0x10, 0, 2, 0, 'X', 0x1F, 0x10, 0, 0}, without[] = {'X', 0x1F, 0x11, 0x1F, 0x10, 'X'};
    CHECK(coop::ReadsButton(with, sizeof(with), 0x101F));
    CHECK(!coop::ReadsButton(without, sizeof(without), 0x101F));
    CHECK(!coop::ReadsButton(with, 6, 0x101F));
    CHECK(!coop::ReadsButton(nullptr, 10, 0x101F));
}

TEST(a_friends_answer_opens_the_game_and_menu_blocks_only)
{
    const uint8_t game[] = {0, 0, 0x51, 0}, menu[] = {1, 0, 0xA8, 1}, use[] = {2, 0, 0x9C, 0}, other[] = {1, 1};
    CHECK(coop::RunsForAnswer(game, 4, 0) && coop::RunsForAnswer(menu, 4, 0));
    CHECK(!coop::RunsForAnswer(use, 4, 0) && !coop::RunsForAnswer(other, 2, 0));
    CHECK(!coop::RunsForAnswer(menu, 4, 3) && !coop::RunsForAnswer(nullptr, 4, 0));
    const uint8_t line[] = {0x10, 0, 6, 0, 1, 0, 0x20, 0, 0, 0}, used[] = {0x10, 0, 6, 0, 2, 0, 0x20, 0, 0, 0};
    CHECK(coop::LengthForAnswer(line, sizeof(line), 4, 0x26) == 6 && coop::LengthForAnswer(line, sizeof(line), 4, 6) == 6);
    CHECK(coop::LengthForAnswer(used, sizeof(used), 4, 0x26) == 0x26 && coop::LengthForAnswer(nullptr, 0, 4, 9) == 9);
    CHECK(coop::LengthForAnswer(line, sizeof(line), 0, 9) == 9);
}

TEST(a_friends_skill_and_pockets_answer_for_them)
{
    coop::AnswerFacts asked;
    asked.Add(0, 35, 60);
    asked.Add(2, 0x13CA9, 3);   // counted, some taken, counted again
    asked.Add(2, 0x13CA9, 1);
    coop::AnswerFacts here(asked.All());
    double v = 0;
    CHECK(here.Next(2, 0x13CA9, v) && v == 3);
    CHECK(here.Next(0, 35, v) && v == 60);
    CHECK(here.Next(0, 35, v) && v == 60);
    CHECK(here.Next(2, 0x13CA9, v) && v == 1);
    CHECK(here.Next(2, 0x13CA9, v) && v == 1);
    v = 7;
    CHECK(!here.Next(0, 36, v) && v == 7);   // not asked there: the host's own
    for (int i = 0; i < 100; ++i)
        asked.Add(0, 1, i);
    CHECK(asked.All().size() == kMaxPlayerFacts);
}

TEST(the_hosts_variables_wait_a_moment_after_our_answer)
{
    coop::LateVars late;
    CHECK(!late.Keep({5, 1, 10}, 1000));
    late.Answered(5, 1000);
    CHECK(late.Keep({5, 1, 10}, 1100) && late.Keep({5, 1, 11}, 1200) && late.Keep({5, 2, 20}, 1200));
    CHECK(!late.Keep({6, 1, 10}, 1200));
    CHECK(late.Due(1300).empty());
    late.Answered(5, 2000);   // the next box, answered too
    CHECK(late.Due(1000 + coop::LateVars::kMs).empty());
    std::vector<ScriptVar> due = late.Due(2000 + coop::LateVars::kMs);
    CHECK(due.size() == 2 && due[0] == (ScriptVar{5, 1, 11}) && due[1] == (ScriptVar{5, 2, 20}));
    CHECK(!late.Keep({5, 1, 12}, 2001 + coop::LateVars::kMs) && late.Due(9000).empty());
}

TEST(two_players_dont_answer_the_same_box_at_once)
{
    coop::AnswerTurns turns;
    CHECK(turns.Take(5, 1, 1000));
    CHECK(turns.Take(5, 1, 1100));
    CHECK(!turns.Take(5, 0, 1200));
    CHECK(turns.Take(6, 0, 1200));
    CHECK(turns.Take(5, 0, 1100 + coop::AnswerTurns::kMs));
}

TEST(a_friends_box_answer_reaches_the_host_with_who_sent_it)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    BoxAnswer rig;
    rig.ref = 0x000ACDA3;
    rig.script = 0x000ACD53;
    rig.button = 1;
    a.SendBoxAnswer(rig);
    std::vector<coop::Coop::BoxAnswerFrom> got;
    CHECK(RunUntil({&host, &a}, [&] {
        for (auto& q : host.TakeBoxAnswers())
            got.push_back(q);
        return !got.empty();
    }));
    CHECK(got.size() == 1 && got[0].playerId == a.MyPlayerId() && got[0].answer.ref == rig.ref);
    host.SendBoxAnswer(rig);
    RunUntil({&host, &a}, [&] { return false; }, 200);
    CHECK(host.TakeBoxAnswers().empty() && a.TakeBoxAnswers().empty());
    a.Stop();
    host.Stop();
}

TEST(a_friends_quest_command_reaches_the_host_with_who_sent_it)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    QuestCommand bear{QuestCommandKind::CompleteObjective, 0x000F8892, 30, 1};
    a.SendQuestCommand(bear);
    std::vector<coop::Coop::QuestCommandFrom> got;
    CHECK(RunUntil({&host, &a}, [&] {
        for (auto& q : host.TakeQuestCommands())
            got.push_back(q);
        return !got.empty();
    }));
    CHECK(got.size() == 1 && got[0].playerId == a.MyPlayerId() && got[0].command == bear);
    host.SendQuestCommand(bear);
    RunUntil({&host, &a}, [&] { return false; }, 200);
    CHECK(host.TakeQuestCommands().empty() && a.TakeQuestCommands().empty());
    a.Stop();
    host.Stop();
}

TEST(progress_watcher_shares_own_gains_only)
{
    coop::ProgressWatcher w;
    coop::Gain g = w.Look(1000, 50);
    CHECK(g.xp == 0 && g.karma == 0);
    g = w.Look(1025, 50);
    CHECK(g.xp == 25 && g.karma == 0);
    w.Expect(40, -10);
    g = w.Look(1065, 40);
    CHECK(g.xp == 0 && g.karma == 0);
    w.Expect(40, 0);
    g = w.Look(1110, 40);
    CHECK(g.xp == 5 && g.karma == 0);
    w.Expect(0, 50);
    g = w.Look(1110, 60);
    CHECK(g.karma == 0);
    g = w.Look(1110, 35);
    CHECK(g.karma == -25);
    g = w.Look(500, 0);
    CHECK(g.xp == 0 && g.karma == 0);
}

TEST(progress_and_reputation_messages_round_trip_and_checks)
{
    auto progress = [](const Progress& in, Progress& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::Progress && Decode(r, out);
    };
    Progress out;
    CHECK(progress({2, 150, -5}, out) && out.playerId == 2 && out.xp == 150 && out.karma == -5);
    CHECK(!progress({0, 0, 0}, out));
    CHECK(!progress({0, -1, 0}, out));
    CHECK(!progress({0, kMaxXpGain + 1, 0}, out));
    CHECK(!progress({0, 0, kMaxKarmaChange + 1}, out));
    auto reps = [](const std::vector<Reputation>& in, std::vector<Reputation>& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::Reputations && Decode(r, out);
    };
    std::vector<Reputation> in{{0x11E662, 25, 0}, {0x11E663, 0, 40}}, got;
    CHECK(reps(in, got) && got == in);
    CHECK(!reps({}, got));
    CHECK(!reps({{0, 1, 1}}, got));
    CHECK(!reps({{0xFF000001, 1, 1}}, got));
    CHECK(!reps({{0x11E662, -1, 0}}, got));
}

TEST(a_friends_xp_reaches_only_the_host_and_the_hosts_totals_reach_every_friend)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    a.ShareProgress(30, 2);
    std::vector<Progress> atHost, atB, atA;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& p : host.TakeProgress()) atHost.push_back(p);
        for (auto& p : b.TakeProgress()) atB.push_back(p);
        for (auto& p : a.TakeProgress()) atA.push_back(p);
        return !atHost.empty();
    }));
    CHECK((atHost.size() == 1 && atHost[0].playerId == a.MyPlayerId() && atHost[0].xp == 30 && atHost[0].karma == 2));
    host.SendPartyProgress({1200, -40, 3, 7});
    net::PartyProgress gotA, gotB;
    bool hasA = false, hasB = false;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        hasA = hasA || a.TakePartyProgress(gotA);
        hasB = hasB || b.TakePartyProgress(gotB);
        for (auto& p : b.TakeProgress()) atB.push_back(p);
        return hasA && hasB;
    }));
    CHECK(gotA == (net::PartyProgress{1200, -40, 3, 7}) && gotB == gotA);
    CHECK(atB.empty() && atA.empty());
    net::PartyProgress none;
    CHECK(!host.TakePartyProgress(none));
    a.SendPartyProgress({1, 1, 1, 1});
    CHECK(!RunUntil({&host, &a, &b}, [&] { return b.TakePartyProgress(none); }, 300));
    a.Stop();
    b.Stop();
    host.Stop();
}

TEST(party_progress_round_trips_and_checks)
{
    auto party = [](const net::PartyProgress& in, net::PartyProgress& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::PartyProgress && Decode(r, out);
    };
    net::PartyProgress out;
    CHECK(party({0, 0, 0, 0}, out) && out == (net::PartyProgress{0, 0, 0, 0}));
    CHECK(party({52000, -1000, 140, 900}, out) && out == (net::PartyProgress{52000, -1000, 140, 900}));
    CHECK(!party({-1, 0, 0, 0}, out));
    CHECK(!party({net::kMaxXp + 1, 0, 0, 0}, out));
    CHECK(!party({0, kMaxKarmaChange + 1, 0, 0}, out));
    CHECK(!party({0, 0, -1, 0}, out));
    CHECK(!party({0, 0, 0, net::kMaxKills + 1}, out));
}

TEST(talk_lock_lets_one_player_talk_at_a_time)
{
    coop::TalkLock lock;
    CHECK(lock.MayTalk(0) && lock.MayTalk(2));
    CHECK(lock.Report(2, true, 0x1234));
    CHECK(lock.Busy() && lock.Talker() == 2 && lock.Npc() == 0x1234);
    CHECK(!lock.Report(0, true, 0x5678));
    CHECK(!lock.MayTalk(0) && lock.MayTalk(2));
    CHECK(lock.Report(2, true, 0x9999));
    CHECK(lock.Npc() == 0x9999);
    CHECK(lock.Report(0, false, 0));
    CHECK(lock.Busy() && lock.Talker() == 2);
    CHECK(lock.Report(2, false, 0));
    CHECK(!lock.Busy() && lock.Npc() == 0 && lock.MayTalk(0));
    CHECK(lock.Report(0, true, 0x5678));
    lock.Left(3);
    CHECK(lock.Busy() && lock.Talker() == 0);
    lock.Left(0);
    CHECK(!lock.Busy());
}

TEST(dialogue_messages_round_trip_and_checks)
{
    auto talk = [](const TalkState& in, TalkState& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::TalkState && Decode(r, out);
    };
    TalkState t;
    CHECK(talk({2, true, 0x104C0C}, t) && t.playerId == 2 && t.talking && t.npc == 0x104C0C);
    CHECK(talk({1, true, 0}, t) && t.talking && t.npc == 0);
    CHECK(talk({1, false, 0x104C0C}, t) && !t.talking && t.npc == 0);
    CHECK(!talk({1, true, 0x14}, t));
    {
        Bytes b{static_cast<uint8_t>(MsgType::TalkState), 1, 2, 0, 0, 0, 0};
        Reader r(b);
        MsgType type;
        CHECK(r.Type(type) && !Decode(r, t));
    }
    auto line = [](const DialogueLine& in, DialogueLine& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType type;
        return r.Type(type) && type == MsgType::DialogueLine && Decode(r, out);
    };
    DialogueLine l;
    CHECK(line({0x10F1A2, true, 0xFF000801}, l) && l.info == 0x10F1A2 && l.onEnd && l.speaker == 0xFF000801);
    CHECK((line({0x10F1A2, true, 0x104C0C, 513, {{0x104A2D, 1}, {0xF, 0}}}, l) && l.seq == 513 && l.held.size() == 2 &&
        l.held[0] == HeldItem{0x104A2D, 1} && l.held[1] == HeldItem{0xF, 0}));
    CHECK(!line({0, false, 0x104C0C}, l));
    CHECK(!line({0xFF000123, false, 0x104C0C}, l));
    CHECK(!line({0x10F1A2, false, 0}, l));
    CHECK(line({0x10F1A2, true, 0x104C0C, 7, {{0x144C3E, 100}}, 6}, l) && l.seq == 7 && l.heard == 6 &&
        l.held.size() == 1);
    CHECK(!line({0x10F1A2, false, 0x14}, l));
    {
        DialogueLine asked{0x10F1A2, true, 0x104C0C, 8, {{0x31DD8, 1}}, 7};   // a perk the script names, and stats
        asked.stats.tagged = 0x2010;
        asked.stats.special[2] = 9;
        CHECK(line(asked, l) && l.stats == asked.stats && l.held == asked.held);
        asked.stats.tagged = 1 << TalkerStats::kSkills;
        CHECK(!line(asked, l));   // no such skill
    }
}

TEST(one_conversation_at_a_time_and_only_the_talkers_lines_reach_the_host)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    a.SetMyConversation(true, 0x104C0C);
    CHECK(RunUntil({&host, &a, &b}, [&] { return b.Talk().Busy() && a.Talk().Busy(); }));
    CHECK(b.Talk().Talker() == a.MyPlayerId() && b.Talk().Npc() == 0x104C0C);
    CHECK(a.MayTalk() && !b.MayTalk() && !host.MayTalk());
    host.SetMyConversation(true, 0x111111);
    CHECK(host.Talk().Talker() == a.MyPlayerId());
    b.SetMyConversation(true, 0x222222);
    b.SendDialogueLine({0x10F1A2, false, 0x222222});
    a.SendDialogueLine({0x10F1A3, false, 0x104C0C});
    std::vector<coop::Coop::DialogueLineFrom> lines;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& l : host.TakeDialogueLines()) lines.push_back(l);
        return !lines.empty();
    }));
    CHECK(lines.size() == 1 && lines[0].playerId == a.MyPlayerId() && lines[0].line.info == 0x10F1A3);
    CHECK(host.Talk().Talker() == a.MyPlayerId() && host.Talk().Npc() == 0x104C0C);
    a.SetMyConversation(false, 0);
    CHECK(RunUntil({&host, &a, &b}, [&] { return !b.Talk().Busy() && !host.Talk().Busy(); }));
    b.SetMyConversation(true, 0x222222);
    CHECK(RunUntil({&host, &a, &b}, [&] { return a.Talk().Busy() && a.Talk().Talker() == b.MyPlayerId(); }));
    b.Stop();
    CHECK(RunUntil({&host, &a}, [&] { return !a.Talk().Busy() && !host.Talk().Busy(); }));
    a.Stop();
    host.Stop();
}

TEST(subtitles_reach_everyone_else_and_only_from_the_talker)
{
    auto sub = [](const Subtitle& in, Subtitle& out) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::Subtitle && Decode(r, out);
    };
    Subtitle s;
    auto said = [](uint32_t speaker, uint32_t topic, uint32_t info, uint8_t response, std::string text) {
        Subtitle m;
        m.speaker = speaker;
        m.topic = topic;
        m.info = info;
        m.response = response;
        m.text = std::move(text);
        return m;
    };
    CHECK(sub(said(0x104E85, 0x10F1A0, 0x10F1A2, 2, "Well hey there, neighbor."), s) && s.speaker == 0x104E85 &&
        s.text == "Well hey there, neighbor." && s.topic == 0x10F1A0 && s.info == 0x10F1A2 && s.response == 2 &&
        !s.stop);
    CHECK(sub(said(0x104E85, 0, 0, 0, "Text only"), s) && s.info == 0);
    CHECK(!sub(said(0x104E85, 0, 0x10F1A2, 0, "A line without its topic"), s));
    CHECK(!sub(said(0x104E85, 0x10F1A0, 0xFF000001, 0, "Made while playing"), s));
    CHECK(!sub(said(0x104E85, 0, 0, 0, ""), s));
    CHECK(!sub(said(0x14, 0, 0, 0, "Hi"), s));
    CHECK(!sub(said(0x104E85, 0, 0, 0, "two\nlines"), s));
    CHECK(sub(said(0x104E85, 0, 0, 0, std::string(kMaxSubtitleLength + 50, 'a')), s) &&
        s.text.size() == kMaxSubtitleLength);
    Subtitle stop;
    stop.speaker = 0x104E85;
    stop.stop = true;
    stop.text = "ignored";
    CHECK(sub(stop, s) && s.stop && s.text.empty() && s.speaker == 0x104E85);
    Subtitle reply = said(0x104E85, 0x10F1A0, 0x10F1A2, 1, "What happened here?");
    reply.reply = true;
    CHECK(sub(reply, s) && s.reply && !s.stop && s.text == "What happened here?" && s.info == 0x10F1A2);
    CHECK(sub(said(0x104E85, 0, 0, 0, "Not a reply"), s) && !s.reply);

    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    b.ShareSubtitle(said(0x222222, 0, 0, 0, "Not me"));
    a.SetMyConversation(true, 0x104E85);
    CHECK(RunUntil({&host, &a, &b}, [&] { return host.Talk().Busy(); }));
    a.ShareSubtitle(said(0x104E85, 0x10F1A0, 0x10F1A2, 0, "Well hey\nthere"));
    std::vector<Subtitle> atHost, atB, atA;
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& x : host.TakeSubtitles()) atHost.push_back(x);
        for (auto& x : b.TakeSubtitles()) atB.push_back(x);
        for (auto& x : a.TakeSubtitles()) atA.push_back(x);
        return !atHost.empty() && !atB.empty();
    }));
    CHECK(atHost.size() == 1 && atHost[0].text == "Well hey there" && atHost[0].playerId == a.MyPlayerId());
    CHECK(atB.size() == 1 && atB[0].speaker == 0x104E85 && atB[0].info == 0x10F1A2);
    Subtitle stopped;
    stopped.speaker = 0x104E85;
    stopped.stop = true;
    a.ShareSubtitle(stopped);
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& x : b.TakeSubtitles()) atB.push_back(x);
        return atB.size() == 2;
    }));
    CHECK(atB[1].stop && atB[1].speaker == 0x104E85);
    host.TakeSubtitles();
    CHECK(atA.empty());
    a.SetMyConversation(false, 0);
    host.SetMyConversation(true, 0x104C0F);
    host.ShareSubtitle(said(0x104C0F, 0, 0, 0, "Welcome back."));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        for (auto& x : a.TakeSubtitles()) atA.push_back(x);
        return !atA.empty();
    }));
    CHECK(atA.size() == 1 && atA[0].text == "Welcome back." && atA[0].playerId == 0);
    a.Stop();
    b.Stop();
    host.Stop();
}

TEST(nearby_conversations_log_keeps_the_newest_lines_for_a_while)
{
    coop::TalkLog log;
    log.Configure(4, 10000);
    CHECK(log.Update(1000).empty());
    log.Add("Doc Mitchell: Easy now.", 1000);
    log.Add("Ana: Who are you?", 2000);
    auto shown = log.Update(2000);
    CHECK(shown.size() == 2 && shown[0].text == "Doc Mitchell: Easy now." && shown[1].text == "Ana: Who are you?");
    CHECK(shown[0].alpha == 1 && shown[0].id && shown[1].id && shown[0].id != shown[1].id);
    uint32_t ana = shown[1].id;
    shown = log.Update(11000 - coop::TalkLog::kFadeMs / 2);
    CHECK(shown.size() == 2 && shown[0].alpha > 0.4f && shown[0].alpha < 0.6f && shown[1].alpha == 1);
    shown = log.Update(11000);
    CHECK(shown.size() == 1 && shown[0].id == ana);
    CHECK(log.Update(12000).empty());
    for (int i = 0; i < 12; ++i)
        log.Add(std::to_string(i), 20000);
    shown = log.Update(20000);
    CHECK(shown.size() == 4 && shown[0].text == "8" && shown[3].text == "11");
    log.Configure(2, 10000);
    shown = log.Update(20000);
    CHECK(shown.size() == 2 && shown[0].text == "10");
    log.Configure(50, 10);
    for (int i = 0; i < 12; ++i)
        log.Add(std::to_string(i), 20000);
    CHECK(log.Update(20000).size() == coop::TalkLog::kMostLines);
    CHECK(log.Update(20000 + coop::TalkLog::kFadeMs).empty());
    log.Clear();
    log.Configure(4, 10000);
    log.Add("Wraps", 0xFFFFF000u);
    shown = log.Update(0x00000100u);
    CHECK(shown.size() == 1 && shown[0].text == "Wraps");
    CHECK(coop::TalkLine("Easy Pete", "Who are you?") == "EASY PETE: Who are you?");
    CHECK(coop::TalkLine("", "Just text") == "Just text");
}

TEST(the_conversations_log_goes_where_its_set_and_stays_on_screen)
{
    auto at = [](float x, float y, float height) { return coop::PlaceTalkLog(x, y, 1700, 960, 600, height); };
    coop::TalkLogCorner c = at(2, 25, 100);
    CHECK(c.x == 34 && c.y == 240);
    c = at(50, 50, 100);
    CHECK(c.x == 850 && c.y == 480);
    c = at(0, 0, 100);
    CHECK(c.x == 8 && c.y == 8);
    c = at(100, 100, 100);
    CHECK(c.x == 1092 && c.y == 852);
    c = at(100, 100, 300);
    CHECK(c.y == 652);
    c = at(0, 90, 2000);
    CHECK(c.y == 8);
    CHECK(coop::PlaceTalkLog(100, 0, 1700, 960, 1200, 100).x == 492);
    CHECK(coop::PlaceTalkLog(100, 0, 1700, 960, 200, 100).x == 1492);

    auto above = [](float hpX, float hpTop, float width, float height) {
        return coop::PlaceTalkLogAboveHp(hpX, hpTop, 1700, 960, width, height);
    };
    c = above(100, 800, 600, 100);
    CHECK(c.x == 100 && c.y == 692);
    c = above(100, 800, 600, 300);
    CHECK(c.x == 100 && c.y == 492);
    CHECK(c.y + 300 + coop::kTalkLogAboveHp == 800);
    c = above(100, 800, 600, 900);
    CHECK(c.y == 8);
    c = above(1500, 800, 600, 100);
    CHECK(c.x == 1092);
    c = above(-50, -20, 600, 100);
    CHECK(c.x == 8 && c.y == 8);
}

TEST(the_conversations_preview_shows_as_many_lines_as_the_log_would)
{
    CHECK(coop::TalkLogPreview(4).size() == 4);
    CHECK(coop::TalkLogPreview(1).size() == 1);
    CHECK(coop::TalkLogPreview(0).empty());
    CHECK(coop::TalkLogPreview(-1).empty());
    CHECK(coop::TalkLogPreview(99).size() == coop::TalkLog::kMostLines);
    bool slotUsed[coop::TalkLog::kMostLines] = {};
    for (const coop::TalkLog::Shown& line : coop::TalkLogPreview(10))
    {
        CHECK(line.id != 0 && line.alpha == 1.0f && !line.text.empty());
        CHECK(!slotUsed[line.id % coop::TalkLog::kMostLines]);
        slotUsed[line.id % coop::TalkLog::kMostLines] = true;
    }
}

TEST(the_conversations_log_settings_are_read_safely)
{
    std::string path = (std::filesystem::temp_directory_path() / ("nvcoop_test_talklog-" + std::to_string(GetCurrentProcessId()) + ".ini")).string();
    auto write = [&](const char* text) {
        if (FILE* f = nullptr; fopen_s(&f, path.c_str(), "wb") == 0 && f)
        {
            std::fputs(text, f);
            std::fclose(f);
        }
    };
    write("[Settings]\r\niTalkLogPlace=7\r\niTalkLogX=-5\r\niTalkLogY=250\r\niTalkLogWidth=50\r\n"
        "iTalkLogAlign=3\r\nbTalkLogPreview=2\r\n");
    Config c;
    c.LoadPlayer(path);
    CHECK(c.talkLogPlace == 0 && c.talkLogX == 2 && c.talkLogY == 25 && c.talkLogWidth == 600);
    CHECK(c.talkLogAlign == 0 && !c.talkLogPreview);
    write("[Settings]\r\niTalkLogPlace=1\r\niTalkLogX=100\r\niTalkLogY=0\r\niTalkLogWidth=1200.0000\r\n"
        "iTalkLogAlign=1\r\nbTalkLogPreview=1\r\n");
    c.LoadPlayer(path);
    CHECK(c.talkLogPlace == 1 && c.talkLogX == 100 && c.talkLogY == 0 && c.talkLogWidth == 1200);
    CHECK(c.talkLogAlign == 1 && c.talkLogPreview);
    c.EndTalkLogPreview(path);
    CHECK(!c.talkLogPreview);
    Config again;
    again.talkLogPreview = true;
    again.LoadPlayer(path);
    CHECK(!again.talkLogPreview);
    std::filesystem::remove(path);
}

TEST(detached_quest_scripts_are_back_only_for_the_call)
{
    int a, b, other;
    void* first = nullptr;
    void* second = nullptr;
    void* taken = &other;
    std::vector<coop::DetachedSlot> detached{{&first, &a}, {&second, &b}, {&taken, &a}};
    bool seen = coop::WithDetachedPutBack(detached, [&] { return first == &a && second == &b && taken == &other; });
    CHECK(seen);
    CHECK(first == nullptr && second == nullptr);
    CHECK(taken == &other);
    CHECK(!detached[0].putBack && !detached[1].putBack && !detached[2].putBack);
    CHECK(coop::WithDetachedPutBack(detached, [&] { return first == &a; }) && first == nullptr);
    std::vector<coop::DetachedSlot> none;
    CHECK(coop::WithDetachedPutBack(none, [] { return 7; }) == 7);
}

TEST(only_the_games_own_quests_are_the_hosts_to_run)
{
    CHECK(coop::IsGameFile("FalloutNV.esm") && coop::IsGameFile("falloutnv.ESM") && coop::IsGameFile("DeadMoney.esm"));
    CHECK(!coop::IsGameFile("The Mod Configuration Menu.esp") && !coop::IsGameFile("Real Time Menus - Fixes.esm"));
    std::vector<std::string> order{"FalloutNV.esm", "DeadMoney.esm", "Real Time Menus - Fixes.esm",
        "The Mod Configuration Menu.esp"};
    CHECK(coop::FromGameFile(0x0010F1A2, order) && coop::FromGameFile(0x01000ADE, order));
    CHECK(!coop::FromGameFile(0x02000800, order) && !coop::FromGameFile(0x03000ADE, order));
    CHECK(!coop::FromGameFile(0x07000ADE, order));
}

TEST(the_host_runs_the_big_story_mods_quests_on_its_own)
{
    std::vector<std::string> ttw{"FalloutNV.esm", "DeadMoney.esm", "TaleofTwoWastelands.esm", "YUPTTW.esm"};
    std::vector<std::string> mods = coop::WithStoryMods({}, ttw);
    CHECK(mods.size() == 1 && mods[0] == "TaleOfTwoWastelands.esm");
    CHECK(coop::HostRunsQuestsOf(0x02000ADE, ttw, mods) && !coop::HostRunsQuestsOf(0x03000ADE, ttw, mods));
    CHECK(coop::WithStoryMods({"taleoftwowastelands.ESM"}, ttw).size() == 1);
    std::vector<std::string> both{"FalloutNV.esm", "TaleOfTwoWastelands.esm", "NewCalifornia.esm"};
    CHECK(coop::WithStoryMods({"Quest Mod.esp"}, both).size() == 3);
    CHECK(coop::WithStoryMods({"Quest Mod.esp"}, both)[0] == "Quest Mod.esp");
    std::vector<std::string> plain{"FalloutNV.esm", "Quest Mod.esp"};
    CHECK(coop::WithStoryMods({}, plain).empty());
}

TEST(the_host_runs_the_quests_of_the_mods_it_lists)
{
    std::vector<std::string> order{"FalloutNV.esm", "Quest Mod.esp", "The Mod Configuration Menu.esp"};
    std::vector<std::string> listed{"quest mod.ESP"};
    CHECK(coop::HostRunsQuestsOf(0x0010F1A2, order, listed) && coop::HostRunsQuestsOf(0x01000ADE, order, listed));
    CHECK(!coop::HostRunsQuestsOf(0x02000ADE, order, listed));
    CHECK(!coop::HostRunsQuestsOf(0x01000ADE, order, {}));
    CHECK(!coop::HostRunsQuestsOf(0xFF000ADE, order, listed));

    std::vector<std::string> dlc{"FalloutNV.esm", "DeadMoney.esm"};
    CHECK(coop::IsPerPlayerQuest(0x01006E93, dlc) && !coop::HostRunsQuestsOf(0x01006E93, dlc, {}));
    CHECK(coop::IsPerPlayerQuest(0x0100E882, dlc) && !coop::HostRunsQuestsOf(0x0100E882, dlc, {}));
    CHECK(!coop::IsPerPlayerQuest(0x01000FBF, dlc) && coop::HostRunsQuestsOf(0x01000FBF, dlc, {}));
    CHECK(!coop::IsPerPlayerQuest(0x00006E93, dlc));
    CHECK(coop::IsPerPlayerQuest(0x000CE959, dlc) && !coop::HostRunsQuestsOf(0x000CE959, dlc, {}));
    CHECK(coop::HostRunsQuestsOf(0x001411A8, dlc, {}) && !coop::SharesVariablesOf(0x001411A8, dlc, {}));
    CHECK(coop::SharesVariablesOf(0x0010F1A2, dlc, {}) && !coop::SharesVariablesOf(0x000CE959, dlc, {}));
    for (uint32_t own : {0x00161869u, 0x0014B0C8u, 0x0016511Cu})   // they end an effect on one player's screen
        CHECK(coop::IsPerPlayerQuest(own, dlc) && !coop::HostRunsQuestsOf(own, dlc, {}));
    std::vector<std::string> road{"FalloutNV.esm", "LonesomeRoad.esm"};
    CHECK(coop::IsPerPlayerQuest(0x00174095, road) && coop::IsPerPlayerQuest(0x0100CDCE, road));   // the canteen, auto-inject
    CHECK(!coop::IsPerPlayerQuest(0x0000CDCE, road) && !coop::IsPerPlayerQuest(0x01174095, road));
    std::vector<std::string> blues{"FalloutNV.esm", "OldWorldBlues.esm"};
    CHECK(coop::IsPerPlayerQuest(0x0100BE3D, blues) && !coop::HostRunsQuestsOf(0x0100BE3D, blues, {}));   // the stealth suit
    CHECK(!coop::SharesVariablesOf(0x0100BE3D, blues, {}) && !coop::TakesFriendProgress(0x0100BE3D, blues, {}));
    CHECK(!coop::IsPerPlayerQuest(0x01006D8D, blues) && !coop::IsPerPlayerQuest(0x0000BE3D, blues));   // its tests are the host's
    CHECK(coop::InCombatForOwnQuest(true, false, false) && coop::InCombatForOwnQuest(false, true, false));
    CHECK(!coop::InCombatForOwnQuest(false, false, false) && !coop::InCombatForOwnQuest(true, true, true));
    uint32_t quietSince = 0;
    CHECK(!coop::SuitQuietEnds(true, 1000, quietSince) && !coop::SuitQuietEnds(true, 27000, quietSince));
    CHECK(coop::SuitQuietEnds(true, 28000, quietSince) && quietSince == 0);
    CHECK(!coop::SuitQuietEnds(true, 40000, quietSince) && !coop::SuitQuietEnds(false, 41000, quietSince));
    CHECK(!coop::SuitQuietEnds(true, 80000, quietSince) && quietSince == 80000);
    CHECK(coop::HealsEveryone(0x001768BC, dlc) && coop::HealsEveryone(0x0101402D, dlc));
    CHECK(coop::HealsEveryone(0x01009239, road) && !coop::HealsEveryone(0x01009239, dlc));
    CHECK(!coop::HealsEveryone(0x00174092, dlc) && !coop::HealsEveryone(0x001413D1, dlc));   // a sip, a disguise
    CHECK(!coop::HealsEveryone(0x01013F28, dlc) && !coop::HealsEveryone(0, dlc) && !coop::HealsEveryone(0x021768BC, dlc));

    Bytes b = Encode(Welcome{1, "Host", {"Quest Mod.esp", "Other.esm"}});
    Reader r(b);
    MsgType t;
    Welcome w;
    CHECK(r.Type(t) && Decode(r, w) && w.questMods == (std::vector<std::string>{"Quest Mod.esp", "Other.esm"}));
    Bytes bad = Encode(Welcome{1, "Host", {"..\\evil.esp"}});
    Reader br(bad);
    CHECK(br.Type(t) && !Decode(br, w));

    coop::Coop host, buddy;
    host.SetQuestMods({"Quest Mod.esp", "not a plugin.txt"});
    CHECK(host.QuestMods() == std::vector<std::string>{"Quest Mod.esp"});
    buddy.SetQuestMods({"Mine.esp"});
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK(RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; }));
    CHECK(buddy.QuestMods() == std::vector<std::string>{"Quest Mod.esp"});
    buddy.Stop();
    host.Stop();
}

TEST(waiting_needs_everyone_to_agree)
{
    coop::WaitVote v;
    CHECK(!v.Start(1, 0, false, {0, 1, 2}, 0) && !v.Start(1, 25, false, {0, 1, 2}, 0));
    CHECK(v.Start(1, 8, true, {0, 1, 2}, 1000) && v.IsOpen() && v.Hours() == 8 && v.Sleep());
    CHECK(!v.Asked(1) && v.Asked(0) && v.Asked(2));
    CHECK(!v.Start(2, 4, false, {0, 1, 2}, 1000));
    v.Answer(0, true);
    CHECK(v.Check(2000) == coop::WaitVote::Outcome::Open);
    v.Answer(5, true);
    v.Answer(2, true);
    CHECK(v.Check(2000) == coop::WaitVote::Outcome::Passed && !v.IsOpen());
    CHECK(v.Start(0, 2, false, {0, 1, 2}, 0));
    v.Answer(1, true);
    v.Answer(2, false);
    CHECK(v.Check(10) == coop::WaitVote::Outcome::Refused && v.RefusedBy() == 2);
    CHECK(v.Start(0, 2, false, {0, 1}, 0));
    CHECK(v.Check(coop::WaitVote::kAnswerMs - 1) == coop::WaitVote::Outcome::Open);
    CHECK(v.Check(coop::WaitVote::kAnswerMs) == coop::WaitVote::Outcome::Refused && v.RefusedBy() == net::kNobody);
    CHECK(v.Start(1, 2, false, {0, 1}, 0));
    v.Answer(0, false);
    CHECK(v.Check(10) == coop::WaitVote::Outcome::Refused && v.RefusedBy() == 0);
    CHECK(v.Start(0, 2, false, {0, 1, 2}, 0));
    v.Answer(1, true);
    v.Left(2);
    CHECK(v.Check(10) == coop::WaitVote::Outcome::Passed);
    CHECK(v.Start(1, 2, false, {0, 1}, 0));
    v.Left(1);
    CHECK(!v.IsOpen() && v.Check(10) == coop::WaitVote::Outcome::Open);
    CHECK(v.Start(1, 2, false, {0, 1}, 0));
    v.Cancel(0);
    CHECK(v.IsOpen());
    v.Cancel(1);
    CHECK(!v.IsOpen());
}

TEST(bad_wait_and_clock_messages_are_rejected)
{
    auto ask = [](uint8_t hours, uint8_t sleep) {
        Writer w(MsgType::WaitAsk);
        w.U8(hours);
        w.U8(sleep);
        Bytes b = w.Take();
        Reader r(b);
        MsgType t;
        WaitAsk m;
        return r.Type(t) && Decode(r, m);
    };
    CHECK(ask(0, 0) && ask(24, 1) && !ask(25, 0) && !ask(4, 2));
    auto time = [](GameTime in) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        GameTime out;
        return r.Type(t) && t == MsgType::GameTime && Decode(r, out) && out.hour == in.hour && out.day == in.day;
    };
    CHECK(time(GameTime{6.36f, 8.65f, 19, 9, 2281}));
    CHECK(!time(GameTime{6.36f, 25.f, 19, 9, 2281}) && !time(GameTime{6.36f, 8.f, 0, 9, 2281}) &&
        !time(GameTime{6.36f, 8.f, 19, 12, 2281}) && !time(GameTime{-1.f, 8.f, 19, 9, 2281}));
    Bytes b = Encode(WaitResult{1, true, 0, false, 0});
    Reader r(b);
    MsgType t;
    WaitResult m;
    CHECK(r.Type(t) && !Decode(r, m));
}

TEST(a_scene_for_everyone_starts_only_with_everyone_there)
{
    using G = coop::BothGate;
    using R = net::GateReady;
    using W = net::GateWhere;
    using P = net::GatePhase;
    using Y = net::GateWhy;
    G g;
    auto begin = [&](W other) {
        g.Forget();
        CHECK(g.Start(0, 1, {0, 1}, 0) && !g.Start(0, 0, {0, 1}, 0));
        CHECK(!g.Check(10) && g.Now() == P::Waiting);   // nobody has said how they are
        g.Status(1, R::Busy, W::There, 10);             // our own box is open: not busy
        g.Status(0, R::Free, other, 10);
    };
    CHECK(!g.Start(coop::kGateCount, 0, {0, 1}, 0));
    begin(W::Near);   // near: no question
    CHECK(g.Check(20) && g.Now() == P::Bringing && !g.Check(30));
    g.Status(0, R::Free, W::There, 40);
    CHECK(g.Check(50) && g.Now() == P::Started && !g.IsOpen() && !g.Check(60));
    begin(W::Far);
    CHECK(g.Check(20) && g.Now() == P::Asking);
    g.Answer(1, true);   // the asker's own yes isn't one
    CHECK(!g.Check(30));
    g.Status(0, R::Busy, W::Far, 40);   // the question is a menu
    CHECK(!g.Check(50));
    g.Answer(0, true);
    CHECK(g.Check(60) && g.Now() == P::Bringing);
    g.Status(0, R::Loading, W::Far, 70);   // on the way
    CHECK(!g.Check(80) && !g.Check(4900));
    g.Status(1, R::Free, W::There, 20000);
    CHECK(!g.Check(20001));   // the other says nothing: still loading
    g.Status(0, R::Free, W::There, 20010);
    CHECK(g.Check(20020) && g.Now() == P::Started);

    auto stops = [&](Y why, uint8_t who) { return g.Check(100) && g.Now() == P::Stopped && g.Reason() == why && g.Who() == who; };
    begin(W::Far);
    g.Check(20);
    g.Answer(0, false);
    CHECK(stops(Y::SaidNo, 0));
    begin(W::Far);
    g.Check(20);
    g.CallOff(0);   // only the one at the gate can
    CHECK(!g.Check(30));
    g.CallOff(1);
    CHECK(stops(Y::CalledOff, 1));
    for (auto [ready, why] : {std::pair{R::Fighting, Y::Fighting}, {R::Down, Y::Down}, {R::Loading, Y::Loading},
        {R::NoPlace, Y::NoPlace}})
    {
        begin(W::Far);
        g.Status(0, ready, W::Far, 50);
        CHECK(stops(why, 0));
    }
    begin(W::Near);
    g.Check(20);
    g.Status(1, R::Free, W::Near, 50);   // walks off
    CHECK(stops(Y::CalledOff, 1));
    begin(W::Far);
    g.Left(1);
    CHECK(stops(Y::Left, 1));
    begin(W::Far);
    g.Left(0);   // the last other one: nobody to wait for
    CHECK(g.Check(100) && g.Now() == P::Bringing);
    begin(W::Far);
    CHECK(g.Check(G::kSilentMs + 1000) && g.Reason() == Y::Loading);

    auto keep = [&](R ready, uint32_t from, uint32_t to) {
        for (uint32_t t = from; t < to; t += 1000)
        {
            g.Status(0, ready, W::Far, t);
            g.Status(1, R::Busy, W::There, t);
            if (g.Check(t) && g.Now() == P::Stopped)
                return t;
        }
        return 0u;
    };
    begin(W::Far);
    uint32_t at = keep(R::Busy, 1000, 200000);
    CHECK(at > G::kBusyMs && at < G::kBusyMs + 2000 && g.Reason() == Y::WaitedTooLong && g.Who() == 0);
    begin(W::Far);
    CHECK(keep(R::Busy, 1000, 5000) == 0 && g.Now() == P::Waiting && g.Who() == 0);
    at = keep(R::Free, 5000, 200000);   // the talk ends: then the question, without an answer
    CHECK(at > G::kAnswerMs && at < G::kAnswerMs + 7000 && g.Reason() == Y::NoAnswer && g.Who() == 0);
    begin(W::Far);
    g.Check(20);
    g.Answer(0, true);
    at = keep(R::Free, 1000, 200000);
    CHECK(at > G::kBringMs && g.Reason() == Y::NotThere && g.Who() == 0);
}

TEST(orris_is_hired_for_everyone)
{
    int walks = 0;
    for (const coop::GateId& g : coop::kGates)
    {
        CHECK((g.line != 0) == (g.kind == coop::GateKind::Walk));
        if (g.line)
        {
            ++walks;
            CHECK(g.ref == coop::kOrris && g.line == coop::kOrrisHireLine && g.caps == -coop::kOrrisPrice && !g.waits);
            CHECK(coop::GuardLineOf(g.line).ref == 0);   // not a guard who follows one player
        }
    }
    CHECK(walks == 1);
}

TEST(gate_messages_survive_the_trip)
{
    auto say = [](GateSay in) {
        Bytes b = Encode(in);
        Reader r(b);
        MsgType t;
        GateSay out;
        return r.Type(t) && t == MsgType::GateSay && Decode(r, out) && out.word == in.word && out.ready == in.ready &&
            out.where == in.where && out.spot == in.spot;
    };
    CHECK(say({GateWord::Ask, 0, GateReady::Free, GateWhere::There, {0x01000001, 1, 2, 3, 0.5f}}));
    CHECK(say({GateWord::Status, 0, GateReady::NoPlace, GateWhere::Near, {}}));
    CHECK(!say({GateWord::Ask, 0, GateReady::Free, GateWhere::There, {}}));   // nowhere
    CHECK(!say({static_cast<GateWord>(9), 0, GateReady::Free, GateWhere::There, {}}));
    GateState in{true, 3, GatePhase::Stopped, GateWhy::Loading, 0, 1, 0, {5, 1, 2, 3, 4}};
    Bytes b = Encode(in);
    Reader r(b);
    MsgType t;
    GateState out;
    CHECK(r.Type(t) && t == MsgType::GateState && Decode(r, out) && out == in);
}

TEST(a_friend_at_a_gate_waits_for_the_host_and_the_host_can_say_no)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    GateSay ask{GateWord::Ask, 0, GateReady::Free, GateWhere::There, {0x3C, 10, 20, 30, 0}};
    CHECK(!a.Gate().on);
    host.SetGatesOn(true);
    CHECK(RunUntil({&host, &a}, [&] { return a.Gate().on; }));
    auto status = [&](GateWhere hosts) {
        host.SayAtGate({GateWord::Status, 0, GateReady::Free, hosts, {}});
        a.SayAtGate({GateWord::Status, 0, GateReady::Busy, GateWhere::There, {}});
    };
    a.SayAtGate(ask);
    CHECK(RunUntil({&host, &a}, [&] { status(GateWhere::Far); return a.Gate().phase == GatePhase::Asking; }));
    CHECK(a.Gate().by == a.MyPlayerId() && a.Gate().spot == ask.spot);
    host.SayAtGate({GateWord::No, 0, GateReady::Free, GateWhere::Far, {}});
    CHECK(RunUntil({&host, &a}, [&] { return a.Gate().phase == GatePhase::Stopped; }));
    CHECK(a.Gate().why == GateWhy::SaidNo && a.Gate().who == host.MyPlayerId());
    uint8_t run = a.Gate().run;
    a.SayAtGate(ask);
    CHECK(RunUntil({&host, &a}, [&] { status(GateWhere::Far); return a.Gate().phase == GatePhase::Asking; }));
    CHECK(a.Gate().run != run);
    host.SayAtGate({GateWord::Yes, 0, GateReady::Free, GateWhere::Far, {}});
    CHECK(RunUntil({&host, &a}, [&] { return a.Gate().phase == GatePhase::Bringing; }));
    coop::Pose to;
    uint8_t leader = 0;
    CHECK(host.TakeTravel(to, leader) && leader == a.MyPlayerId() && to.space == 0x3C && to.x == 10);
    CHECK(RunUntil({&host, &a}, [&] { status(GateWhere::There); return a.Gate().phase == GatePhase::Started; }));
    a.Stop();
    host.Stop();
}

TEST(a_wait_vote_reaches_everyone_and_everyone_waits)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined;
    }));
    using Kind = coop::Coop::WaitEvent::Kind;
    std::vector<coop::Coop::WaitEvent> atHost, atA, atB;
    auto take = [&] {
        for (auto& e : host.TakeWaitEvents()) atHost.push_back(e);
        for (auto& e : a.TakeWaitEvents()) atA.push_back(e);
        for (auto& e : b.TakeWaitEvents()) atB.push_back(e);
    };
    a.AskToWait(6, false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return !atHost.empty() && !atB.empty(); }));
    CHECK(atHost[0].kind == Kind::Asked && atHost[0].requester == a.MyPlayerId() && atHost[0].hours == 6);
    CHECK(atB[0].kind == Kind::Asked && atA.empty());
    host.AnswerWait(true);
    b.AnswerWait(true);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return atA.size() == 1 && atB.size() == 2 && atHost.size() == 2; }));
    CHECK(atA[0].kind == Kind::Start && atA[0].hours == 6 && !atA[0].sleep);
    CHECK(atB[1].kind == Kind::Start && atHost[1].kind == Kind::Start);
    atHost.clear(), atA.clear(), atB.clear();
    host.AskToWait(8, true);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return !atA.empty() && !atB.empty(); }));
    CHECK(atA[0].kind == Kind::Asked && atA[0].sleep && atHost.empty());
    b.AnswerWait(false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return atHost.size() == 1 && atA.size() == 2; }));
    CHECK(atHost[0].kind == Kind::Refused && atHost[0].refusedBy == b.MyPlayerId());
    CHECK(atA[1].kind == Kind::Refused);
    atHost.clear(), atA.clear(), atB.clear();
    a.AskToWait(2, false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return !atB.empty(); }));
    a.AskToWait(0, false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return atB.size() == 2; }));
    CHECK(atB[1].kind == Kind::Refused && atB[1].refusedBy == kNobody);
    atHost.clear(), atA.clear(), atB.clear();
    a.AskToWait(3, false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return !atHost.empty() && !atB.empty(); }));
    b.AnswerWait(true);
    host.AnswerWait(false);
    CHECK(RunUntil({&host, &a, &b}, [&] { take(); return atA.size() == 1 && atB.size() == 2; }));
    CHECK(atA[0].kind == Kind::Refused && atA[0].refusedBy == 0 && atB[1].kind == Kind::Refused);
    host.SetMyGameTime(GameTime{6.5f, 12.f, 20, 9, 2281});
    GameTime heard;
    CHECK(RunUntil({&host, &a, &b}, [&] { return a.TakeGameTime(heard); }));
    CHECK(heard.hour == 12.f && heard.day == 20);
    a.Stop();
    b.Stop();
    host.Stop();
}

TEST(linked_save_names_are_plain_and_stay_in_the_save_folder)
{
    CHECK(coop::SaveNameOf("Quicksave.fos") == "Quicksave" && coop::SaveNameOf("Save 12 - Alex, Goodsprings") ==
        "Save 12 - Alex, Goodsprings");
    CHECK(coop::SaveNameOf("..\\..\\Windows\\x.fos").empty() && coop::SaveNameOf("a/b").empty() &&
        coop::SaveNameOf("C:x").empty() && coop::SaveNameOf("").empty() && coop::SaveNameOf(".fos").empty());
    CHECK(coop::SaveNameOf("x\"y").empty() && coop::SaveNameOf(" lead").empty() && coop::SaveNameOf("trail.").empty());
    CHECK(coop::SaveNameOf(std::string(coop::kMaxSaveName + 1, 'a')).empty());
    CHECK(coop::LinkedSaveName("Alex", "Quicksave.fos") == "Co-op - Alex - Quicksave");
    CHECK(coop::LinkedSaveName("A/l\\e:x\"", "Autosave") == "Co-op - Alex - Autosave");
    CHECK(coop::LinkedSaveName("***", "Autosave") == "Co-op - Host - Autosave");
    CHECK(coop::LinkedSaveName("Alex", "bad|name").empty());
    CHECK(coop::SaveForFriend("Alex-Laptop", "2026-10-15 23-27-45") == "Co-op Alex-Laptop 2026-10-15 23-27-45");
    CHECK(coop::SaveForFriend("<>", "2026-10-15 23-27-45") == "Co-op Friend 2026-10-15 23-27-45");
    CHECK(coop::HostSaveOf("Alex", "Co-op - Alex - quicksave.fos") == "quicksave");
    CHECK(coop::HostSaveOf("Alex", "Co-op - Bob - quicksave").empty() && coop::HostSaveOf("Alex", "quicksave").empty());
    CHECK(coop::HostSaveOf("Alex", "Co-op - Alex - ").empty());
    CHECK(coop::IsAutosave("Autosave") && coop::IsAutosave("autosave2") && !coop::IsAutosave("quicksave"));
}

TEST(friends_hear_the_hosts_saves_and_loads)
{
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Alex"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    host.ShareSave("Quicksave.fos", false);
    host.ShareSave("bad|name.fos", false);
    host.ShareSave("Save 3.fos", true);
    std::vector<SaveOrder> heard;
    CHECK(RunUntil({&host, &a}, [&] {
        for (auto& o : a.TakeSaveOrders()) heard.push_back(o);
        return heard.size() >= 2;
    }));
    CHECK(heard.size() == 2 && heard[0].name == "Quicksave" && !heard[0].load && heard[1].name == "Save 3" &&
        heard[1].load);
    CHECK(a.NameOf(0) == "Alex");
    a.Stop();
    host.Stop();
}

TEST(whoever_is_still_on_the_way_isnt_frozen)
{
    coop::Coop host, a, b;
    host.SetTravelCooldownMs(100);
    CHECK(host.Host(kTestPort, "Host"));
    host.SetMyPose({5, 0, 0, 0, 0});
    a.SetMyPose({5, 100, 0, 0, 0});
    b.SetMyPose({5, 200, 0, 0, 0});
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(b.Join("127.0.0.1", kTestPort, "B"));
    std::vector<coop::Coop*> all{&host, &a, &b};
    CHECK(RunUntil(all, [&] { return a.Remotes().size() == 2 && b.Remotes().size() == 2; }));
    RunUntil(all, [] { return false; }, 200);

    host.SetMyPose({7, 0, 0, 0, 0});
    coop::Pose p;
    uint8_t leader;
    bool aGoes = false, bGoes = false;
    CHECK(RunUntil(all, [&] {
        aGoes |= a.TakeTravel(p, leader);
        bGoes |= b.TakeTravel(p, leader);
        return aGoes && bGoes;
    }));
    RunUntil(all, [] { return false; }, 200);
    CHECK(host.Frozen() && !a.Frozen() && !b.Frozen());

    a.SetMyPose({7, 10, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return a.Frozen(); }));
    CHECK(host.Frozen() && !b.Frozen());
    b.SetMyPose({7, 20, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return !host.Frozen() && !a.Frozen() && !b.Frozen(); }));

    RunUntil(all, [] { return false; }, 200);
    a.SetMyPose({9, 0, 0, 0, 0});
    bool hostGoes = false;
    bGoes = false;
    CHECK(RunUntil(all, [&] {
        hostGoes |= host.TakeTravel(p, leader);
        bGoes |= b.TakeTravel(p, leader);
        return hostGoes && bGoes;
    }));
    CHECK(RunUntil(all, [&] { return a.Frozen(); }));
    CHECK(!host.Frozen() && !b.Frozen());
    b.SetMyPose({9, 5, 0, 0, 0});
    RunUntil(all, [] { return false; }, 200);
    CHECK(a.Frozen() && host.FrozenFor() == coop::kHostPlayerId);
    host.SetMyPose({9, 10, 0, 0, 0});
    CHECK(RunUntil(all, [&] { return !host.Frozen() && !a.Frozen() && !b.Frozen(); }));

    // not there yet, but nearer than a teleport: whoever follows has arrived all the same
    float between = (coop::kSamePlaceDistance + coop::kTeleportDistance) / 2, from = 0;
    for (coop::Coop* leads : {&a, &host})
    {
        coop::Coop* follows = leads == &a ? &host : &a;
        float spot = from + 2000 + between;
        leads->SetMyPose({9, from, 0, 0, 0});
        follows->SetMyPose({9, from + 2000, 0, 0, 0});
        b.SetMyPose({9, from + 2000, 0, 0, 0});
        RunUntil(all, [] { return false; }, 200);
        leads->SetMyPose({9, spot, 0, 0, 0});
        bool followsGoes = false;
        bGoes = false;
        CHECK(RunUntil(all, [&] {
            followsGoes |= follows->TakeTravel(p, leader);
            bGoes |= b.TakeTravel(p, leader);
            return followsGoes && bGoes;
        }));
        CHECK(RunUntil(all, [&] { return leads->Frozen(); }));
        b.SetMyPose({9, spot, 0, 0, 0});
        follows->SetMyPose({9, spot, 0, 0, 0});
        CHECK(RunUntil(all, [&] { return !leads->Frozen(); }));
        from = spot;
    }
    b.Stop();
    a.Stop();
    host.Stop();
}

TEST(the_world_waits_until_everyone_has_loaded)
{
    coop::LoadGate g;
    CHECK(!g.Waiting(0));
    g.Expect({1, 2}, 1000);
    CHECK(g.Waiting(1000) && (g.WaitingFor() == 1 || g.WaitingFor() == 2));
    g.Arrived(1);
    g.Arrived(7);
    CHECK(g.Waiting(2000) && g.WaitingFor() == 2);
    g.Left(2);
    CHECK(!g.Waiting(2000));
    g.Expect({3}, 0);
    std::vector<uint8_t> late;
    CHECK(g.Waiting(coop::LoadGate::kMaxWaitMs - 1, &late) && late.empty());
    CHECK(!g.Waiting(coop::LoadGate::kMaxWaitMs, &late) && late.size() == 1 && late[0] == 3);

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Alex"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    host.ShareSave("Quicksave.fos", true);
    CHECK(host.Frozen() && host.FrozenFor() == a.MyPlayerId());
    CHECK(RunUntil({&host, &a}, [&] { return a.Frozen(); }));
    a.LoadedHostSave();
    CHECK(RunUntil({&host, &a}, [&] { return !host.Frozen() && !a.Frozen(); }));
    host.ShareSave("Quicksave.fos", true);
    CHECK(host.Frozen());
    a.Stop();
    CHECK(RunUntil({&host}, [&] { return !host.Frozen(); }));
    host.Stop();
}

TEST(frame_parts_name_the_costly_parts)
{
    coop::FrameParts parts;
    const char* const names[] = {"network", "NPCs", "radio"};
    for (int i = 0; i < 100; ++i)
    {
        parts.Add(0, 0.01);
        parts.Add(1, 0.10);
    }
    parts.Add(2, 1.5);
    parts.Add(7, 50);
    parts.Add(-1, 50);
    CHECK(parts.Report(names, 3, 100, 0.02, 1.0) == "NPCs 0.10 (most 0.10), radio 0.01 (most 1.50)");
    CHECK(parts.Report(names, 3, 100, 0.02, 1.0).empty());
}

TEST(enemies_go_for_the_biggest_threat)
{
    coop::ThreatTable t;
    const uint32_t enemy = 0xFF001346;
    using P = coop::ThreatTable::Player;
    std::vector<P> both = {{0, 3000, false}, {1, 3000, false}};
    t.Hurt(enemy, 0, 10, 1000);
    CHECK(t.Pick(enemy, both, 1000) == 0);
    t.Hurt(enemy, 1, 30, 2000);
    CHECK(t.Pick(enemy, both, 2000) == 1);
    t.Hurt(enemy, 0, 25, 2100);
    CHECK(t.Pick(enemy, both, 2100) == 1);
    t.Hurt(enemy, 0, 30, 2200);
    CHECK(t.Pick(enemy, both, 2200) == 0);
    std::vector<P> hostDown = {{0, 3000, true}, {1, 3000, false}};
    CHECK(t.Pick(enemy, hostDown, 2300) == 1);
    std::vector<P> allDown = {{0, 100, true}, {1, 100, true}};
    CHECK(t.Pick(enemy, allDown, 2300) == -1);
    std::vector<P> friendNear = {{0, 3000, false}, {1, 200, false}};
    CHECK(t.Pick(enemy, friendNear, 12000) == 1);
    CHECK(t.Stale(12000).empty());
    CHECK(t.Stale(23000).size() == 1);
    CHECK(t.Pick(0x1234, both, 1000) == -1);
}

TEST(enemies_leave_a_player_who_is_down)
{
    using P = coop::ThreatTable::Player;
    for (uint8_t down : {uint8_t(0), uint8_t(1)})
    {
        uint8_t up = 1 - down;
        coop::ThreatTable t;
        t.Fights(7, 1000);   // nobody has hurt it
        CHECK((t.Pick(7, std::vector<P>{{down, 100, true}, {up, 2000, false}}, 1000) == up));
        CHECK((t.Pick(7, std::vector<P>{{down, 100, true}, {up, 9000, true}}, 1500) == -1));
        t.Hurt(7, down, 30, 9000);   // revived, and shooting it
        CHECK((t.Pick(7, std::vector<P>{{down, 700, false}, {up, 1500, false}}, 9000) == down));
        CHECK(t.Stale(28000).empty() && t.Stale(29500).size() == 1);

        coop::ThreatTable away;
        away.Fights(7, 1000);
        CHECK((away.Pick(7, std::vector<P>{{down, 100, true}, {up, 9000, false}}, 1000) == -1));   // not in this fight: the game's choice
        away.Hurt(7, up, 5, 1000);
        CHECK((away.Pick(7, std::vector<P>{{down, 100, true}, {up, 9000, false}}, 1000) == up));
    }
}

TEST(enemies_leave_a_player_in_their_own_armour)
{
    using P = coop::ThreatTable::Player;
    coop::ThreatTable t;
    t.Fights(7, 1000);
    CHECK((t.Pick(7, std::vector<P>{{0, 100, true}, {1, 200, false, true}}, 1000) == -1));   // the host is down
    t.Hurt(7, 0, 5, 1500);
    CHECK((t.Pick(7, std::vector<P>{{0, 2900, false}, {1, 100, false, true}}, 9400) == 0));   // nearer, but one of theirs
    t.Hurt(7, 1, 40, 9500);   // who then shoots it
    CHECK((t.Pick(7, std::vector<P>{{0, 2900, false}, {1, 100, false, true}}, 9500) == 1));
}

TEST(shops_keep_the_games_own_stock_but_for_supplies)
{
    CHECK(coop::ScarceInShops(coop::kSupplies));
    CHECK(!coop::ScarceInShops(coop::kGear));
    CHECK(!coop::ScarceInShops(coop::kGear | coop::kSupplies));   // a gun with its rounds
    CHECK(!coop::ScarceInShops(0));                               // caps, parts, books
    size_t chests = 0;
    bool vendortron = false;
    for (const coop::ShopChests& shops : coop::kShopChests)
        for (size_t i = 0; i < shops.count; ++i, ++chests)
        {
            CHECK(shops.bases[i] >> 24 == 0);
            CHECK(i == 0 || shops.bases[i] > shops.bases[i - 1]);   // each once
            vendortron |= shops.bases[i] == 0x0ED4D0;
        }
    CHECK(chests == 77);
    CHECK(vendortron);
}

TEST(supplies_are_scarcer)
{
    CHECK(coop::ScarceChanceNone(0, 0.5f) == 50);
    CHECK(coop::ScarceChanceNone(50, 0.5f) == 75);
    CHECK(coop::ScarceChanceNone(80, 0.5f) == 90);
    CHECK(coop::ScarceChanceNone(100, 0.5f) == 100);
    CHECK(coop::ScarceChanceNone(30, 1.0f) == 30);
}

TEST(bigger_groups_meet_more_enemies)
{
    coop::Reinforcements r;
    auto add = [&r](int players, int enemies, int alive) {
        int extra = 0;
        for (int i = 0; i < enemies; ++i)
        {
            r.EnemyJoined(players);
            extra += r.Take(alive);
        }
        return extra;
    };
    CHECK(add(1, 8, 0) == 0);
    CHECK(add(2, 8, 0) == 4);
    CHECK(add(3, 8, 0) == 8);
    CHECK(add(4, 8, 0) == 8);
    CHECK(add(4, 8, coop::Reinforcements::kMaxAlive) == 0);
    CHECK(r.Take(0) && !r.Take(0));
    r.EnemyJoined(4);
    r.EnemyJoined(4);
    CHECK(r.Take(0) && r.Take(0) && r.Take(0) && !r.Take(0));
    r.Reset();
    for (int i = 0; i < 6; ++i)
        r.EnemyJoined(2);
    int made = 0;
    for (int second = 0; second < 10; ++second)
        if (r.Owed())
            made += r.Take(made);
    CHECK(made == 3 && !r.Owed());
}

TEST(co_op_balanced_gives_fewer_skill_points)
{
    const coop::Balance& b = coop::CoopBalance();
    CHECK(coop::FewerSkillPoints(13, b) == 10);
    CHECK(coop::FewerSkillPoints(15, b) == 12);
    CHECK(coop::FewerSkillPoints(1, b) == 0);
}

TEST(co_op_balanced_ammo_costs_more_and_comes_in_smaller_finds)
{
    const coop::Balance& b = coop::CoopBalance();
    CHECK(coop::AmmoValue(1, b) == 2 && coop::AmmoValue(0, b) == 0 && coop::AmmoValue(7, b) == 14);
    CHECK(coop::AmmoFound(20, b) == 10);
    CHECK(coop::AmmoFound(3, b) == 2);
    CHECK(coop::AmmoFound(1, b) == 1);
    CHECK(coop::AmmoFound(0, b) == 0);
}

TEST(players_looks_reach_everyone)
{
    net::PlayerLooks hers;
    hers.female = true;
    hers.race = 0x19;
    hers.hair = 0x1234;
    hers.eyes = 0x4321;
    hers.hairLength = 0.4f;
    hers.hairColor = 0x00336699;
    for (size_t i = 0; i < net::kFaceValues; ++i)
        hers.face[i] = static_cast<float>(i % 7) - 3.0f;
    hers.headParts = {0x1111, 0x2222};
    hers.name = "Veronica";
    MsgType t;
    net::PlayerLooks back;
    Bytes b = Encode(hers);
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::PlayerLooks && Decode(r, back) && back == hers);
    auto rejected = [&](net::PlayerLooks odd) {
        Bytes x = Encode(odd);
        Reader rx(x);
        net::PlayerLooks m;
        return rx.Type(t) && !Decode(rx, m);
    };
    net::PlayerLooks odd = hers;
    odd.face[5] = 1e6f;
    CHECK(rejected(odd));
    odd = hers;
    odd.hairLength = -1;
    CHECK(rejected(odd));
    odd = hers;
    odd.hair = 0xFF000801;
    CHECK(rejected(odd));
    odd = hers;
    odd.headParts = {0};
    CHECK(rejected(odd));
    odd = hers;
    odd.name = std::string("Bad") + char(10) + "name";
    CHECK(rejected(odd));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    net::PlayerLooks hostLooks;
    hostLooks.race = 0x42;
    host.SetMyLooks(hostLooks);
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    a.SetMyLooks(hers);
    CHECK(RunUntil({&host, &a}, [&] { return host.Looks().size() == 1 && a.Looks().size() == 1; }));
    uint8_t ann = host.Looks().begin()->first;
    CHECK(host.Looks().at(ann) == hers && a.Looks().at(coop::kHostPlayerId).race == 0x42);
    CHECK(host.NameOf(ann) == "Veronica");
    CHECK(a.NameOf(coop::kHostPlayerId) == "Host");
    // a mark hides both names: the log used the first one until the second came
    auto saw = [](const coop::Coop& c, uint8_t id, const char* name) {
        const auto& seen = c.NamesSeen();
        return std::find(seen.begin(), seen.end(), std::pair<uint8_t, std::string>(id, name)) != seen.end();
    };
    CHECK(saw(host, ann, "Ann") && saw(host, ann, "Veronica") && saw(a, coop::kHostPlayerId, "Host"));
    CHECK(a.MyCharactersName() == "Veronica");
    coop::Coop left;
    CHECK(left.Join("127.0.0.1", kTestPort, "Zed") && RunUntil({&host, &a, &left}, [&] {
        return left.InGame() && saw(left, coop::kHostPlayerId, "Host");   // the name comes after the welcome
    }));
    left.Stop();
    CHECK(saw(left, coop::kHostPlayerId, "Host"));
    net::PlayerLooks his;
    his.race = 0x77;
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    b2.SetMyLooks(his);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return b2.Looks().size() == 2 && a.Looks().size() == 2; }));
    CHECK(b2.Looks().at(ann) == hers && b2.Looks().at(coop::kHostPlayerId).race == 0x42);
    uint32_t changes = b2.LooksChanges();
    hers.hairLength = 0.9f;
    a.SetMyLooks(hers);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return b2.LooksChanges() > changes; }));
    CHECK(b2.Looks().at(ann).hairLength == 0.9f);
}

TEST(a_friend_who_then_hosts_sends_only_its_own_looks)
{
    coop::Coop oldHost, me, other;
    net::PlayerLooks hostLooks;
    hostLooks.race = 0x42;
    net::PlayerLooks mine;
    mine.race = 0x19;
    CHECK(oldHost.Host(kTestPort, "Old"));
    oldHost.SetMyLooks(hostLooks);
    CHECK(me.Join("127.0.0.1", kTestPort, "Me"));
    me.SetMyLooks(mine);
    CHECK(RunUntil({&oldHost, &me}, [&] { return me.Looks().count(coop::kHostPlayerId) == 1; }));
    me.Stop();
    oldHost.Stop();
    CHECK(me.Looks().empty());
    CHECK(me.Host(kTestPort, "Me"));
    CHECK(other.Join("127.0.0.1", kTestPort, "Other"));
    CHECK(RunUntil({&me, &other}, [&] { return other.Looks().count(coop::kHostPlayerId) == 1; }));
    for (int i = 0; i < 30; ++i)
    {
        me.Update();
        other.Update();
        Sleep(10);
    }
    CHECK(other.Looks().at(coop::kHostPlayerId).race == 0x19);
    other.Stop();
    me.Stop();
}

TEST(a_friend_not_yet_let_in_takes_no_save_orders)
{
    Session raw;
    CHECK(raw.StartHost(kTestPort, 4));
    coop::Coop a;
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    bool answered = false;
    std::vector<SaveOrder> heard;
    for (int i = 0; i < 300 && heard.empty(); ++i)
    {
        a.Update();
        for (auto& o : a.TakeSaveOrders())
            heard.push_back(o);
        Event ev;
        while (raw.Poll(ev))
            if (ev.kind == Event::Kind::Received && !answered)
            {
                answered = true;
                raw.Send(ev.peer, Encode(SaveOrder{true, "Before"}));
                raw.Send(ev.peer, Encode(Welcome{1, "Host"}));
                raw.Send(ev.peer, Encode(SaveOrder{true, "After"}));
            }
        Sleep(10);
    }
    CHECK(answered && heard.size() == 1 && heard[0].name == "After" && heard[0].load);
    a.Stop();
    raw.Stop();
}

TEST(the_hosts_xp_comes_with_the_welcome)
{
    MsgType t;
    net::Welcome w;
    Bytes b = Encode(net::Welcome{3, "Host", {}, {}, 12345});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::Welcome && Decode(r, w) && w.hostXp == 12345 && w.playerId == 3);
    Bytes odd = Encode(net::Welcome{3, "Host", {}, {}, net::kMaxXp + 1});
    Reader ro(odd);
    CHECK(ro.Type(t) && !Decode(ro, w));

}

TEST(goo_and_ash_go_with_a_death)
{
    MsgType t;
    net::NpcStates states;
    states.timeMs = 5;
    states.space = 0xDA726;
    net::NpcState dead;
    dead.ref = 0x0010706E;
    dead.flags = net::kNpcDead;
    dead.maxHealth = 50;
    dead.limbs = 0x0004;
    dead.pile = net::kPileGoo;
    states.npcs.push_back(dead);
    Bytes b = Encode(states);
    Reader r(b);
    net::NpcStates back;
    CHECK(r.Type(t) && Decode(r, back) && back.npcs.size() == 1 && back.npcs[0].pile == net::kPileGoo &&
        back.npcs[0].limbs == 0x0004);
    for (uint8_t kind : {uint8_t(0), uint8_t(net::kPileLast + 1)})
    {
        Bytes p = Encode(net::NpcPile{0x0010706E, kind});
        Reader rp(p);
        net::NpcPile m;
        CHECK(rp.Type(t) && !Decode(rp, m));
    }
    Bytes ok = Encode(net::NpcPile{0x0010706E, net::kPileAsh});
    Reader ro(ok);
    net::NpcPile m;
    CHECK(ro.Type(t) && t == MsgType::NpcPile && Decode(ro, m) && m.kind == net::kPileAsh);
}

TEST(mines_disarmed_or_gone_reach_everyone)
{
    MsgType t;
    net::MineChange m;
    for (net::MineChange bad : {net::MineChange{0x0010873F, 0}, net::MineChange{0x0010873F, 4},
             net::MineChange{0xFF001378, net::kMineGone}, net::MineChange{0, net::kMineOff}})
    {
        Bytes b = Encode(bad);
        Reader r(b);
        CHECK(r.Type(t) && !Decode(r, m));
    }
    Bytes ok = Encode(net::MineChange{0x0010873F, net::kMineOff});
    Reader ro(ok);
    CHECK(ro.Type(t) && t == MsgType::MineChange && Decode(ro, m) && m.ref == 0x0010873F && m.state == net::kMineOff);

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    a.ReportMine(0x0010873F, net::kMineOff);
    a.ReportMine(0xFF000123, net::kMineGone);
    std::vector<coop::Coop::MineFrom> atHost, atBob, atAnn;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (auto& x : host.TakeMines()) atHost.push_back(x);
        for (auto& x : b2.TakeMines()) atBob.push_back(x);
        for (auto& x : a.TakeMines()) atAnn.push_back(x);
        return !atHost.empty() && !atBob.empty();
    }));
    CHECK(atHost.size() == 1 && atHost[0].change.ref == 0x0010873F && atHost[0].change.state == net::kMineOff &&
        atHost[0].playerId != coop::kHostPlayerId);
    CHECK(atBob.size() == 1 && atBob[0].change.ref == 0x0010873F && atBob[0].change.state == net::kMineOff);
    host.ReportMine(0x0010873F, net::kMineBlown);
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (auto& x : a.TakeMines()) atAnn.push_back(x);
        for (auto& x : b2.TakeMines()) atBob.push_back(x);
        return !atAnn.empty() && atBob.size() == 2;
    }));
    CHECK(atAnn.size() == 1 && atAnn[0].change.state == net::kMineBlown);
    CHECK(atBob[1].change.state == net::kMineBlown && atBob[1].playerId == coop::kHostPlayerId);
    b2.Stop();
    a.Stop();
    host.Stop();
}

namespace
{
    void CheckNoSessionLeftovers(coop::Coop& c)
    {
        CHECK(c.GetRole() == coop::Role::None);
        CHECK(c.Players().empty() && c.Remotes().empty() && c.Npcs().empty());
        CHECK(c.Looks().empty() && c.Anims().empty() && c.PartyPerks().empty() && c.ModAnims().empty());
        CHECK(c.TakeJoinAsks().empty());
        CHECK(c.TakeHits().empty());
        CHECK(c.TakePiles().empty());
        CHECK(c.TakeMines().empty());
        CHECK(c.TakeWelcomed().empty());
        CHECK(c.TakeAttacks().empty());
        CHECK(c.TakeChat().empty());
        CHECK(c.TakeVoice().empty());
        CHECK(c.TakeExplosions().empty());
        CHECK(c.TakeCompanionOrders().empty());
        CHECK(c.TakeContainerChanges().empty());
        CHECK(c.TakeItemRefunds().empty());
        CHECK(c.TakeItemTakes().empty() && c.TakeItemDrops().empty() && c.TakeItemMoves().empty());
        CHECK(c.TakeDoorUses().empty());
        CHECK(c.TakeNpcAttacks().empty());
        CHECK(c.TakeRadioLines().empty());
        CHECK(c.TakePlayerCommands().empty());
        CHECK(c.TakeDesyncNotices().empty());
        CHECK(c.TakeQuestStates().empty());
        CHECK(c.TakeRefEnables().empty());
        CHECK(c.TakeObjectStates().empty());
        CHECK(c.TakeObjectLows().empty());
        CHECK(c.TakeTerminalUses().empty());
        CHECK(c.TakeActivatorUses().empty());
        CHECK(c.TakeQuestCommands().empty());
        CHECK(c.TakeProgress().empty());
        CHECK(c.TakeReputations().empty());
        CHECK(c.TakeReputationGains().empty());
        CHECK(c.TakeTravelMarkers().empty());
        CHECK(c.TakeTeleports().empty());
        CHECK(c.TakeSubtitles().empty());
        CHECK(c.TakeDialogueLines().empty());
        CHECK(c.TakeLineAnswers().empty() && c.TakeScriptVars().empty() && c.TakeScriptVarAsks().empty());
        CHECK(c.PartyItems().empty());
        CHECK(c.TakeSaveOrders().empty());
        CHECK(c.TakeSaveAsks().empty());
        CHECK(c.TakeWaitEvents().empty());
        CHECK(c.TakeDamage() == 0);
        CHECK(!c.TakeRevived());
        CHECK(!c.TakeAskingHost());
        CHECK(!c.TakeLoadRefused());
        CHECK(!c.Frozen());
        net::HealAlly heal;
        CHECK(!c.TakeHeal(heal));
        uint32_t item = 0;
        CHECK(!c.TakeHealRefund(item));
        net::GameOver over;
        CHECK(!c.TakeGameOver(over));
        coop::Pose pose;
        uint8_t leader = 0;
        CHECK(!c.TakeTravel(pose, leader));
        net::GameTime time;
        CHECK(!c.TakeGameTime(time));
        net::PartyProgress party;
        CHECK(!c.TakePartyProgress(party));
    }
}

TEST(stop_forgets_everything_the_session_heard)
{
    coop::Coop host, ann, carl, bob;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(ann.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(carl.Join("127.0.0.1", kTestPort, "Carl"));
    CHECK(RunUntil({&host, &ann, &carl}, [&] {
        return ann.GetFriendState() == coop::FriendState::Joined && carl.GetFriendState() == coop::FriendState::Joined;
    }));

    ann.ReportHit(0x14, 25);
    ann.ReportPile(0x0010706E, net::kPileGoo);
    ann.SendChat("still here?");
    ann.Attack(2);
    ann.ReportMine(0x0010873F, net::kMineOff);
    std::vector<coop::Coop::MineFrom> atCarl;
    CHECK(RunUntil({&host, &ann, &carl}, [&] {
        for (auto& x : carl.TakeMines()) atCarl.push_back(x);
        return !atCarl.empty();
    }));
    host.SetAutoApprove(false);
    CHECK(bob.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &ann, &carl, &bob}, [&] {
        for (const auto& [peer, p] : host.Players())
            if (p.awaitingApproval)
                return true;
        return false;
    }));

    bob.Stop();
    carl.Stop();
    ann.Stop();
    host.Stop();
    CheckNoSessionLeftovers(host);
    CheckNoSessionLeftovers(ann);
    CheckNoSessionLeftovers(carl);
    CheckNoSessionLeftovers(bob);

    host.SetAutoApprove(true);
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(ann.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(RunUntil({&host, &ann}, [&] { return ann.GetFriendState() == coop::FriendState::Joined; }));
    std::vector<uint8_t> welcomed = host.TakeWelcomed();
    CHECK(welcomed.size() == 1);
    CHECK(host.TakeHits().empty() && host.TakePiles().empty() && host.TakeMines().empty() &&
        host.TakeJoinAsks().empty() && host.TakeChat().empty() && host.TakeAttacks().empty());
    ann.ReportHit(0x15, 10);
    std::vector<coop::HitReport> hits;
    CHECK(RunUntil({&host, &ann}, [&] {
        for (auto& h : host.TakeHits()) hits.push_back(h);
        return !hits.empty();
    }));
    CHECK(hits.size() == 1 && hits[0].targetRef == 0x15 && hits[0].damage == 10);
    ann.Stop();
    host.Stop();
}

TEST(mod_server_clear_drops_jobs_and_pieces)
{
    std::string folder = TempFolder("nvcoop_modserver_clear");
    CreateDirectoryA(folder.c_str(), nullptr);
    std::string file = folder + "plugin.esp";
    WriteFile(file, "TES4data");
    coop::ModServer server;
    coop::ModServer::Piece piece;
    CHECK(server.Ask(7, 0, file, 0, 4));
    bool got = false;
    for (int i = 0; i < 300 && !(got = server.Take(piece)); ++i)
        Sleep(10);
    CHECK(got && piece.peer == 7 && piece.piece.ok && piece.piece.data.size() == 4);
    CHECK(server.Ask(7, 1, file, 0, 4));
    server.Clear();
    Sleep(200);
    CHECK(!server.Take(piece));
    CHECK(server.Ask(9, 2, file, 4, 4));
    got = false;
    for (int i = 0; i < 300 && !(got = server.Take(piece)); ++i)
        Sleep(10);
    CHECK(got && piece.peer == 9 && piece.piece.index == 2 && piece.piece.ok);
    DeleteFileA(file.c_str());
    RemoveDirectoryA(folder.c_str());
}

TEST(friend_items_bring_back_what_our_save_lost)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem bottle{0x10A202, 0x10A1F6, 1, false, 10, 0, 0, false};
    items.Heard({0x10A202, 0x10A1F6, 1, true, 10, 0, 0}, 1000);
    auto a = items.Look({bottle}, true, 1000);
    CHECK(a.enable.empty() && a.differ.size() == 1);
    items.Heard({0x10A202, 0x10A1F6, 1, true, 10, 0, 0}, 1200);
    a = items.Look({bottle}, true, 1200);
    CHECK(a.enable == std::vector<uint32_t>{0x10A202} && a.make.empty() && a.takes.empty());
    a = items.Look({bottle}, true, 1500);
    CHECK(a.enable.empty() && a.differ.size() == 1);

    LocalItem maize{0x176357, 0xE9AD1, 1, false, 500, 0, 0, false};
    maize.deleted = true;
    items.Heard({0x176357, 0xE9AD1, 1, true, 500, 0, 0}, 1900);
    items.Look({maize}, true, 1900);
    items.Heard({0x176357, 0xE9AD1, 1, true, 500, 0, 0}, 2000);
    a = items.Look({maize}, true, 2000);
    CHECK(a.make.size() == 1 && a.make[0].ref == 0x176357 && a.enable.empty());
    items.Made(0x176357, 0xFF000300);
    LocalItem copy{0xFF000300, 0xE9AD1, 1, true, 500, 0, 0, false};
    a = items.Look({maize, copy}, true, 2500);
    CHECK(a.make.empty() && a.remove.empty() && a.differ.empty());
    items.Heard({0x176357, 0xE9AD1, 1, false, 500, 0, 0}, 3000);
    a = items.Look({maize, copy}, true, 3000);
    CHECK(a.remove == std::vector<uint32_t>{0xFF000300} && a.takes.empty());
    items.Heard({0x176357, 0xE9AD1, 1, true, 500, 0, 0}, 3900);
    items.Look({maize}, true, 3900);
    items.Heard({0x176357, 0xE9AD1, 1, true, 500, 0, 0}, 4000);
    a = items.Look({maize}, true, 4000);
    CHECK(a.make.size() == 1 && a.make[0].ref == 0x176357);

    items.Made(0x176357, 0xFF000301);
    LocalItem copy2{0xFF000301, 0xE9AD1, 1, true, 500, 0, 0, true};
    items.Look({maize, copy2}, true, 4500);
    copy2.present = false;
    copy2.deleted = true;
    a = items.Look({maize, copy2}, true, 5000);
    CHECK(a.takes.size() == 1 && a.takes[0].ref == 0x176357 && a.make.empty());
    a = items.Look({maize}, true, 5500);
    CHECK(a.make.empty());
}

TEST(friend_items_match_the_hosts_enable_parents)
{
    MsgType t;
    net::ItemStates s;
    net::ItemState bottle{0x10A202, 0x10A1F6, 1, false, 10, 0, 0};
    bottle.parent = 0x168A92;
    bottle.parentOn = false;
    net::ItemState lit = bottle;
    lit.ref = 0x10A203;
    lit.parentOn = true;
    net::ItemState plain{0x171CAA, 0x171CE0, 1, true, 0, 0, 0};
    s.items = {bottle, lit, plain};
    Bytes b = Encode(s);
    Reader r(b);
    net::ItemStates back;
    CHECK(r.Type(t) && Decode(r, back) && back.items.size() == 3 && back.items[0].parent == 0x168A92 &&
        !back.items[0].parentOn && back.items[1].parentOn && back.items[2].parent == 0 && !back.items[2].parentOn);
    net::ItemState odd = bottle;
    odd.parent = 0xFF000010;
    s.items = {odd};
    Bytes ob = Encode(s);
    Reader orr(ob);
    CHECK(orr.Type(t) && !Decode(orr, back));

    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem ours{0x10A202, 0x10A1F6, 1, true, 10, 0, 0, false};
    ours.parent = 0x168A92;
    ours.parentOn = true;
    items.Heard(bottle, 1000);
    auto a = items.Look({ours}, true, 1000);
    CHECK(a.parents.empty());
    a = items.Look({ours}, true, 1500);
    CHECK(a.parents.empty());
    items.Heard(bottle, 4000);
    a = items.Look({ours}, true, 4000);
    CHECK(a.parents.size() == 1 && a.parents[0].ref == 0x168A92 && !a.parents[0].on);
    a = items.Look({ours}, true, 4500);
    CHECK(a.parents.empty());
    coop::FriendItems later;
    later.Heard(bottle, 1000);
    later.Look({ours}, true, 1000);
    ours.parentOn = true;
    net::ItemState nowOn = bottle;
    nowOn.parentOn = true;
    later.Heard(nowOn, 4000);
    a = later.Look({ours}, true, 4000);
    CHECK(a.parents.empty());
}

TEST(friend_items_dont_bring_back_what_the_host_just_took)
{
    using coop::LocalItem;
    coop::FriendItems items;
    LocalItem caps{0xE436D, 0xF, 1, true, 525, -1071, 78, false};
    items.Heard({0xE436D, 0xF, 1, true, 525, -1071, 78}, 1000);
    items.Look({caps}, true, 1000);
    caps.present = false;
    auto a = items.Look({caps}, true, 1500);
    CHECK(a.enable.empty() && a.make.empty() && a.takes.empty());
    a = items.Look({caps}, true, 2000);
    CHECK(a.enable.empty());
    items.Heard({0xE436D, 0xF, 1, false, 525, -1071, 78}, 3000);
    a = items.Look({caps}, true, 3000);
    CHECK(a.enable.empty() && a.differ.empty());
}

TEST(a_friends_own_reputation_changes_reach_the_host)
{
    coop::ReputationWatcher w;
    float fame = 0, infamy = 0;
    CHECK(!w.Look(0x104C22, 15, 0, fame, infamy));
    w.Heard(0x104C22, 0, 0);
    CHECK(!w.Look(0x104C22, 0, 0, fame, infamy));
    CHECK(w.Look(0x104C22, 15, 0, fame, infamy) && fame == 15 && infamy == 0);
    CHECK(!w.Look(0x104C22, 15, 0, fame, infamy));
    w.Heard(0x104C22, 15, 0);
    CHECK(!w.Look(0x104C22, 15, 0, fame, infamy));
    w.Forget();
    CHECK(!w.Look(0x104C22, 30, 0, fame, infamy));

    MsgType t;
    std::vector<net::ReputationGain> got;
    Bytes b = net::EncodeGains({{0x104C22, -5, 15}});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::ReputationGain && net::DecodeGains(r, got) && got.size() == 1 &&
        got[0] == (net::ReputationGain{0x104C22, -5, 15}));
    Bytes none = net::EncodeGains({{0x104C22, 0, 0}});
    Reader rn(none);
    CHECK(rn.Type(t) && !net::DecodeGains(rn, got));
    Bytes huge = net::EncodeGains({{0x104C22, 1e9f, 0}});
    Reader rh(huge);
    CHECK(rh.Type(t) && !net::DecodeGains(rh, got));
    Bytes nan = net::EncodeGains({{0x104C22, std::nanf(""), 0}});
    Reader rq(nan);
    CHECK(rq.Type(t) && !net::DecodeGains(rq, got));

    coop::Coop host, buddy;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(buddy.Join("127.0.0.1", kTestPort, "Buddy"));
    CHECK((RunUntil({&host, &buddy}, [&] { return buddy.GetFriendState() == coop::FriendState::Joined; })));
    buddy.ShareReputationGains({{0x104C22, 0, 15}});
    std::vector<std::pair<uint8_t, net::ReputationGain>> heard;
    CHECK((RunUntil({&host, &buddy}, [&] {
        for (auto& g : host.TakeReputationGains())
            heard.push_back(g);
        return !heard.empty();
    })));
    CHECK((heard.size() == 1 && heard[0].second == net::ReputationGain{0x104C22, 0, 15}));
}

TEST(a_place_anyone_can_fast_travel_to_everyone_can)
{
    coop::TravelWatcher w;
    CHECK(w.Look(0x10C69A));
    CHECK(!w.Look(0x10C69A));
    w.Heard(0x0E1A1B);
    CHECK(!w.Look(0x0E1A1B) && w.Known() == 2);
    w.Forget();
    CHECK(w.Look(0x10C69A));

    MsgType t;
    std::vector<uint32_t> got;
    Bytes b = net::EncodeTravelMarkers({0x10C69A, 0x0E1A1B});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::TravelMarkers && net::DecodeTravelMarkers(r, got) &&
        got == (std::vector<uint32_t>{0x10C69A, 0x0E1A1B}));
    Bytes made = net::EncodeTravelMarkers({0xFF000801});
    Reader rm(made);
    CHECK(rm.Type(t) && !net::DecodeTravelMarkers(rm, got));
    Bytes none = net::EncodeTravelMarkers({});
    Reader rn(none);
    CHECK(rn.Type(t) && !net::DecodeTravelMarkers(rn, got));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    a.ShareTravelMarkers({0x10C69A});
    std::vector<uint32_t> atHost, atBob;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (uint32_t m : host.TakeTravelMarkers())
            atHost.push_back(m);
        return !atHost.empty();
    }));
    CHECK(atHost == std::vector<uint32_t>{0x10C69A});
    host.ShareTravelMarkers(atHost);
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (uint32_t m : b2.TakeTravelMarkers())
            atBob.push_back(m);
        return !atBob.empty();
    }));
    CHECK(atBob == std::vector<uint32_t>{0x10C69A});
}

TEST(a_players_furniture_animation_reaches_the_others)
{
    const std::string chair = "Meshes\\Characters\\_Male\\IdleAnims\\DynamicIdle_ChairSit.kf";
    CHECK(net::IsAnimPath(chair));
    CHECK(net::IsAnimPath("characters\\_male\\idleanims\\stool.KF"));
    CHECK(!net::IsAnimPath("Meshes\\Characters\\..\\..\\..\\x.kf"));
    CHECK(!net::IsAnimPath("C:\\Windows\\x.kf"));
    CHECK(!net::IsAnimPath("Characters\\_Male\\x.nif"));
    CHECK(!net::IsAnimPath("Textures\\x.kf"));
    CHECK(!net::IsAnimPath("Characters\\x\" ; tcl \".kf"));
    MsgType t;
    net::PlayerAnim m;
    Bytes bad = Encode(net::PlayerAnim{1, "Characters/_Male/x.kf"});
    Reader rb(bad);
    CHECK(rb.Type(t) && t == MsgType::PlayerAnim && !Decode(rb, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    uint8_t ann = a.MyPlayerId();
    a.SetMyAnim(chair);
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        auto h = host.Anims().find(ann), b = b2.Anims().find(ann);
        return h != host.Anims().end() && h->second == chair && b != b2.Anims().end() && b->second == chair;
    }));
    a.SetMyAnim("");
    CHECK(RunUntil({&host, &a, &b2}, [&] { return !host.Anims().count(ann) && !b2.Anims().count(ann); }));
    host.SetMyAnim(chair);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return a.Anims().count(coop::kHostPlayerId) == 1; }));
    coop::Coop late;
    CHECK(late.Join("127.0.0.1", kTestPort, "Cat"));
    CHECK(RunUntil({&host, &a, &b2, &late}, [&] { return late.Anims().count(coop::kHostPlayerId) == 1; }));
}

TEST(party_perks_reach_everyone_and_leave_with_their_player)
{
    MsgType t;
    net::PartyPerks m;
    Bytes b = Encode(net::PartyPerks{2, coop::kScrounger | coop::kCertifiedTech});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::PartyPerks && Decode(r, m) && m.player == 2 &&
        m.perks == (coop::kScrounger | coop::kCertifiedTech));
    Bytes bad = Encode(net::PartyPerks{2, 0x10});
    Reader rb(bad);
    CHECK(rb.Type(t) && !Decode(rb, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    uint8_t ann = a.MyPlayerId();
    a.SetMyPartyPerks(coop::kThemsGoodEatin);
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        auto h = host.PartyPerks().find(ann), o = b2.PartyPerks().find(ann);
        return h != host.PartyPerks().end() && h->second == coop::kThemsGoodEatin && o != b2.PartyPerks().end() &&
            o->second == coop::kThemsGoodEatin;
    }));
    CHECK(a.PartyPerks().empty());
    host.SetMyPartyPerks(coop::kFortuneFinder | 0x80);
    CHECK(host.MyPartyPerks() == coop::kFortuneFinder);
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.PartyPerks().count(coop::kHostPlayerId) == 1 && b2.PartyPerks().count(coop::kHostPlayerId) == 1;
    }));
    coop::Coop late;
    CHECK(late.Join("127.0.0.1", kTestPort, "Cat"));
    CHECK(RunUntil({&host, &a, &b2, &late}, [&] {
        return late.PartyPerks().count(coop::kHostPlayerId) == 1 && late.PartyPerks().count(ann) == 1;
    }));
    a.Stop();
    CHECK(RunUntil({&host, &b2, &late}, [&] {
        return !host.PartyPerks().count(ann) && !b2.PartyPerks().count(ann) && !late.PartyPerks().count(ann);
    }));
}

TEST(party_perks_kill_loot_and_odds)
{
    using namespace coop;
    CHECK(KillLoot(kThemsGoodEatin, 0, false, false) == kThemsGoodEatin);
    CHECK(KillLoot(kThemsGoodEatin, 0, false, true) == 0);
    CHECK(KillLoot(kCertifiedTech | kThemsGoodEatin, 0, false, true) == kCertifiedTech);
    CHECK(KillLoot(kThemsGoodEatin, kThemsGoodEatin, true, false) == 0);
    CHECK(KillLoot(kThemsGoodEatin, kThemsGoodEatin, false, false) == kThemsGoodEatin);
    CHECK(KillLoot(kThemsGoodEatin, 0, true, false) == kThemsGoodEatin);
    CHECK(KillLoot(kScrounger | kFortuneFinder, 0, false, false) == 0);

    CHECK(OddsTarget(true, true, 100, 25, 100) < 0);
    CHECK(OddsTarget(true, false, 25, 25, 100) < 0);
    CHECK(OddsTarget(false, true, 100, 25, 100) == 25);
    CHECK(OddsTarget(false, true, 25, 25, 100) < 0);
    CHECK(OddsTarget(false, false, 25, 25, 100) == 100);
    CHECK(OddsTarget(false, false, 100, 25, 100) < 0);
    CHECK(OddsTarget(false, false, 60, 25, 100) < 0);

    KillCredits k;
    k.Hit(0x1234, 0, 1000);
    k.Hit(0x1234, 2, 1500);
    k.Hit(0x5678, 1, 1000);
    CHECK(k.Recent(2000).size() == 2);
    CHECK(k.Died(0x1234, 2000) == 2);
    CHECK(k.Died(0x1234, 2000) == -1);
    CHECK(k.Died(0x5678, 1000 + KillCredits::kCreditMs + 1) == -1);
    k.Hit(0x9999, 1, 3000);
    CHECK(k.Recent(3000 + KillCredits::kCreditMs + 1).empty());
    for (uint32_t i = 1; i <= KillCredits::kMax + 10; ++i)
        k.Hit(i, 1, 4000 + i);
    CHECK(k.Size() == KillCredits::kMax);
    CHECK(k.Died(1, 4200) == -1 && k.Died(KillCredits::kMax + 10, 4200) == 1);
}

TEST(a_players_speed_and_mod_animations_reach_the_others)
{
    MsgType t;
    PlayerState state;
    Bytes s = Encode(PlayerState{1, 0, 0, 0, 0, 0, 0, 0, 0x201, 0, 610});
    Reader rs(s);
    CHECK(rs.Type(t) && Decode(rs, state) && state.runSpeed == 610);

    const std::string sprint = "characters\\_male\\em_sprintm\\mtfastforward.kf";
    CHECK(net::IsAnimPath(sprint));
    CHECK(net::IsAnimPath("meshes\\animgroupoverride\\em_prone\\_male\\sneakmtidle.kf"));
    net::PlayerModAnims m;
    Bytes b = Encode(net::PlayerModAnims{2, {sprint}});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::PlayerModAnims && Decode(r, m) && m.paths == std::vector<std::string>{sprint});
    Bytes bad = Encode(net::PlayerModAnims{2, {"textures\\x.kf"}});
    Reader rb(bad);
    CHECK(rb.Type(t) && !Decode(rb, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    uint8_t ann = a.MyPlayerId();
    a.SetMyModAnims({sprint});
    CHECK(RunUntil({&host, &a, &b2}, [&] { return host.ModAnims().count(ann) && b2.ModAnims().count(ann); }));
    a.SetMyModAnims({});
    CHECK(RunUntil({&host, &a, &b2}, [&] { return !host.ModAnims().count(ann) && !b2.ModAnims().count(ann); }));
}

TEST(join_addresses_are_checked)
{
    std::string host;
    uint16_t port = 27960;
    CHECK(net::ParseHostAddress("203.0.113.5", host, port) && host == "203.0.113.5" && port == 27960);
    CHECK(net::ParseHostAddress(" 100.64.1.2:27961 ", host, port) && host == "100.64.1.2" && port == 27961);
    CHECK(net::ParseHostAddress("my-pc.tailnet.ts.net", host, port) && host == "my-pc.tailnet.ts.net");
    port = 27960;
    CHECK(!net::ParseHostAddress("", host, port));
    CHECK(!net::ParseHostAddress("1.2.3.4:0", host, port));
    CHECK(!net::ParseHostAddress("1.2.3.4:70000", host, port));
    CHECK(!net::ParseHostAddress("1.2.3.4:", host, port));
    CHECK(!net::ParseHostAddress("http://1.2.3.4", host, port));
    CHECK(!net::ParseHostAddress("1.2.3.4 5.6.7.8", host, port) && port == 27960);
}

TEST(the_teleporter_brings_a_player_or_goes_to_them)
{
    MsgType t;
    net::Teleport m;
    Bytes b = Encode(net::Teleport{2, 0});
    Reader r(b);
    CHECK(r.Type(t) && t == MsgType::Teleport && Decode(r, m) && m.mover == 2 && m.target == 0);
    Bytes self = Encode(net::Teleport{2, 2});
    Reader rs(self);
    CHECK(rs.Type(t) && !Decode(rs, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined &&
            a.Remotes().count(b2.MyPlayerId()) && b2.Remotes().count(a.MyPlayerId());
    }));
    a.AskTeleport(b2.MyPlayerId(), a.MyPlayerId());
    std::vector<uint8_t> bob;
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (uint8_t p : b2.TakeTeleports())
            bob.push_back(p);
        return !bob.empty();
    }));
    CHECK(bob == std::vector<uint8_t>{a.MyPlayerId()});
    a.AskTeleport(a.MyPlayerId(), coop::kHostPlayerId);
    CHECK(a.TakeTeleports() == std::vector<uint8_t>{coop::kHostPlayerId});
    a.AskTeleport(b2.MyPlayerId(), coop::kHostPlayerId);
    std::vector<uint8_t> host0;
    RunUntil({&host, &a, &b2}, [&] {
        for (uint8_t p : b2.TakeTeleports())
            bob.push_back(p);
        for (uint8_t p : host.TakeTeleports())
            host0.push_back(p);
        return false;
    }, 300);
    CHECK(bob.size() == 1 && host0.empty());
    b2.AskTeleport(coop::kHostPlayerId, b2.MyPlayerId());
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        for (uint8_t p : host.TakeTeleports())
            host0.push_back(p);
        return !host0.empty();
    }));
    CHECK(host0 == std::vector<uint8_t>{b2.MyPlayerId()});
}

TEST(the_host_tells_friends_when_enemies_fight_them)
{
    MsgType t;
    net::Fighting m;
    Bytes on = Encode(net::Fighting{true});
    Reader r(on);
    CHECK(r.Type(t) && t == MsgType::Fighting && Decode(r, m) && m.fighting);
    Bytes bad = on;
    bad.back() = 2;
    Reader rb(bad);
    CHECK(rb.Type(t) && !Decode(rb, m));

    coop::Coop host, a, b2;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b2.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b2}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b2.GetFriendState() == coop::FriendState::Joined;
    }));
    CHECK(!a.HostSaysFighting() && !b2.HostSaysFighting());
    uint8_t ann = 0;
    for (const auto& [id, remote] : host.Remotes())
        if (remote.name == "Ann")
            ann = id;
    CHECK(ann != 0);
    host.SetFighting(ann, true);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return a.HostSaysFighting(); }));
    CHECK(!b2.HostSaysFighting());
    host.SetFighting(ann, false);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return !a.HostSaysFighting(); }));
    host.SetFighting(ann, true);
    CHECK(RunUntil({&host, &a, &b2}, [&] { return a.HostSaysFighting(); }));
    a.Stop();
    CHECK(!a.HostSaysFighting());
    b2.Stop();
    host.Stop();
}

TEST(a_stack_merged_away_is_seen_gone)
{
    int a, b, c, merged;
    coop::StackNode third{&c, nullptr}, second{&b, &third}, head{&a, &second};
    CHECK(coop::HoldsStack(&head, &a) && coop::HoldsStack(&head, &b) && coop::HoldsStack(&head, &c));
    CHECK(!coop::HoldsStack(&head, &merged));
    coop::StackNode none{nullptr, nullptr};
    CHECK(!coop::HoldsStack(&none, &a));
    CHECK(!coop::HoldsStack(nullptr, &a));
    coop::StackNode broken{&b, nullptr};
    broken.next = &broken;
    CHECK(coop::HoldsStack(&broken, &a));
}

TEST(a_replayed_use_leaves_the_other_player_alone)
{
    using coop::UseCommand;
    coop::UseCommandFacts f;
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.replaying = true;
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.screenOrControls = f.controls = true;
    CHECK(coop::ForUse(f) == UseCommand::NotHere);
    f.ownUse = true;
    CHECK(coop::ForUse(f) == UseCommand::NotHere);
    coop::UseCommandFacts menu;
    menu.replaying = true;
    menu.opensScreen = true;
    CHECK(coop::ForUse(menu) == UseCommand::NotHere);
    coop::UseCommandFacts moved;
    moved.replaying = true;
    moved.onOurPlayer = true;
    CHECK(coop::ForUse(moved) == UseCommand::NotHere);
}

TEST(where_only_a_friend_is_a_script_leaves_the_host_alone)
{
    using coop::UseCommand;
    coop::UseCommandFacts f;
    f.friendsPlace = true;
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.onOurPlayer = true;                 // gifts and what it takes go on as before
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.kills = true;
    CHECK(coop::ForUse(f) == UseCommand::NotHere);
    coop::UseCommandFacts screen;
    screen.friendsPlace = screen.screenOrControls = true;
    CHECK(coop::ForUse(screen) == UseCommand::TheirsAlone);
    screen.replaying = true;              // the friend's own use: their game did it already
    CHECK(coop::ForUse(screen) == UseCommand::NotHere);
    coop::UseCommandFacts message;
    message.friendsPlace = message.opensScreen = true;
    CHECK(coop::ForUse(message) == UseCommand::NotHere);
}

TEST(a_use_scripts_conversation_is_the_users)
{
    using coop::UseCommand;
    CHECK(coop::ForUseConversation(true, false) == UseCommand::NotHere);
    CHECK(coop::ForUseConversation(true, true) == UseCommand::NotHere);
    CHECK(coop::ForUseConversation(false, true) == UseCommand::OursAlone);
    CHECK(coop::ForUseConversation(false, false) == UseCommand::AsUsual);
}

TEST(a_friends_line_uses_things_in_the_friends_game)
{
    using coop::LineActivate;
    auto f = [](bool line, bool them, bool script, bool activator) {
        return coop::ForLineActivate({line, them, script, activator});
    };
    CHECK(f(true, true, false, false) == LineActivate::InTheirGame);   // let through a door
    CHECK(f(true, true, true, false) == LineActivate::ScriptHere);     // a door's script: the world's, so the host's
    CHECK(f(true, true, true, true) == LineActivate::ScriptHere);      // a searching trigger
    CHECK(f(true, true, false, true) == LineActivate::AsUsual);
    CHECK(f(true, false, false, false) == LineActivate::AsUsual);      // the guard uses it, not the friend
    CHECK(f(false, true, false, false) == LineActivate::AsUsual);      // no friend's line running

    CHECK(coop::OwnTopic(0x159A1D, true) == 0x159A1D);
    CHECK(coop::OwnTopic(coop::kGreetingTopic, true) == 0);
    CHECK(coop::OwnTopic(0x159A1D, false) == 0);
    CHECK(coop::OwnTopic(0, false) == 0);
}

TEST(an_npcs_greeting_goes_to_the_closest_player)
{
    coop::Pose monroe;
    monroe.space = 0xDA726, monroe.x = 54467, monroe.y = 20588;
    auto at = [](uint8_t id, uint32_t space, float x, float y) {
        coop::PlayerAt p;
        p.id = id, p.pose.space = space, p.pose.x = x, p.pose.y = y;
        return p;
    };
    uint8_t closest = 9;
    CHECK(!coop::ClosestPlayer(monroe, {}, closest));
    CHECK(!coop::ClosestPlayer(monroe, {at(1, 0x14C723, 54467, 20588)}, closest));
    CHECK(coop::ClosestPlayer(monroe, {at(0, 0xDA726, 54547, 20888), at(1, 0xDA726, 54467, 20838)}, closest));
    CHECK(closest == 1);
    CHECK(coop::ClosestPlayer(monroe, {at(2, 0xDA726, 54467, 20688), at(0, 0xDA726, 54467, 20488)}, closest));
    CHECK(closest == 0);
}

TEST(the_host_hands_out_each_greeting_once)
{
    coop::Greetings g;
    constexpr uint32_t monroe = 0x10C6DE, now = 1000;
    CHECK(g.HostGreeted(monroe, 0, 0, now) == 0);
    CHECK(g.FriendAsks(monroe, 1, 1, false, now));
    CHECK(g.HostGreeted(monroe, 0, 0, now + 100) == coop::Greetings::kNobody);
    CHECK(!g.FriendAsks(monroe, 2, 2, false, now + 200));
    CHECK(g.HostGreeted(monroe, 0, 0, now + coop::Greetings::kHoldMs) == 0);
    coop::Greetings h;
    CHECK(h.HostGreeted(monroe, 0, 1, now) == 1);
    CHECK(!h.FriendAsks(monroe, 1, 1, false, now + 50));
    coop::Greetings t;   // talking to player 1 already: not theirs a second time, and not held back afterwards
    CHECK(t.HostGreeted(monroe, 0, 1, now, 1) == coop::Greetings::kNobody);
    CHECK(t.HostGreeted(monroe, 0, 0, now, 1) == coop::Greetings::kNobody);
    CHECK(t.HostGreeted(monroe, 0, 0, now, 0) == 0 && t.HostGreeted(monroe, 0, 1, now + 1) == 1);
    coop::Greetings k;
    CHECK(!k.FriendAsks(monroe, 1, 0, false, now));
    CHECK(!k.FriendAsks(monroe, 1, 1, true, now));
    CHECK(k.FriendAsks(monroe, 1, 1, false, now));
    coop::GreetAsks asks;
    CHECK(asks.MayAsk(monroe, now));
    CHECK(!asks.MayAsk(monroe, now + 100));
    CHECK(asks.MayAsk(monroe + 1, now + 100));
    CHECK(asks.MayAsk(monroe, now + coop::GreetAsks::kEveryMs));
}

TEST(a_greet_message_carries_one_npc_from_the_game_files)
{
    using namespace net;
    Bytes b = Encode(Greet{0x10C6DE});
    Reader r(b);
    MsgType type;
    Greet g;
    CHECK(r.Type(type) && type == MsgType::Greet && Decode(r, g) && g.npc == 0x10C6DE && g.topic == 0);
    Bytes talk = Encode(Greet{0x0F3BD5, 0x125427});
    Reader rt(talk);
    CHECK(rt.Type(type) && Decode(rt, g) && g.npc == 0x0F3BD5 && g.topic == 0x125427);
    Bytes made = Encode(Greet{0x0F3BD5, 0xFF000801});
    Reader rm(made);
    CHECK(rm.Type(type) && !Decode(rm, g));
    for (uint32_t bad : {0u, 0x14u, 0xFF000801u})
    {
        Bytes x = Encode(Greet{bad});
        Reader rx(x);
        Greet gx;
        CHECK(rx.Type(type) && !Decode(rx, gx));
    }
    Bytes shortOne = Encode(Greet{0x10C6DE});
    shortOne.pop_back();
    Reader rs(shortOne);
    Greet gs;
    CHECK(rs.Type(type) && !Decode(rs, gs));
}

TEST(our_own_use_keeps_its_controls_to_itself)
{
    using coop::UseCommand;
    coop::UseCommandFacts f;
    f.ownUse = true;
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.screenOrControls = f.controls = true;
    CHECK(coop::ForUse(f) == UseCommand::OursAlone);
    f.friendGame = true;
    CHECK(coop::ForUse(f) == UseCommand::OursAlone);
    f.controls = false;
    CHECK(coop::ForUse(f) == UseCommand::AsUsual);
    f.friendGame = false;
    CHECK(coop::ForUse(f) == UseCommand::OursAlone);
    coop::UseCommandFacts trigger;
    trigger.screenOrControls = trigger.controls = true;
    CHECK(coop::ForUse(trigger) == UseCommand::AsUsual);
}

TEST(an_objects_own_explosion_isnt_sent)
{
    CHECK(coop::ShareExplosion(true, false, false));
    CHECK(coop::ShareExplosion(false, true, false));
    CHECK(!coop::ShareExplosion(false, false, false));
    CHECK(!coop::ShareExplosion(true, false, true));
    CHECK(!coop::ShareExplosion(false, true, true));
}

TEST(our_own_use_never_leaves_us_locked)
{
    using Step = coop::OwnUseLock::Step;
    coop::OwnUseLock l;
    CHECK(!l.On() && l.Update(1000, true, false) == Step::None);
    l.Locked(1000, 0x0F);
    CHECK(l.On() && l.Switches() == 0x0F);
    CHECK(l.Update(5000, true, false) == Step::None);
    CHECK(l.Update(9000, false, false) == Step::Over);
    CHECK(!l.On() && !l.ConversationClosed());
    l.Locked(10000, 0x01);
    CHECK(l.ConversationClosed());
    CHECK(l.Update(10000 + coop::OwnUseLock::kMs - 1, true, false) == Step::None);
    CHECK(l.Update(10000 + coop::OwnUseLock::kMs, true, false) == Step::GiveBack);
    l.Clear();
    l.Locked(0xFFFFF000u, 0x01);
    CHECK(l.Update(0xFFFFF000u + 30000, true, true) == Step::None);
    CHECK(l.Update(0xFFFFF000u + 30000 + coop::OwnUseLock::kMs - 1, true, false) == Step::None);
    CHECK(l.Update(0xFFFFF000u + 30000 + coop::OwnUseLock::kMs, true, false) == Step::GiveBack);
}

TEST(a_copy_is_unprotected_then_killed_at_the_next_look)
{
    using Do = coop::CopyKill::Do;
    coop::CopyKill k;
    CHECK(k.Step(1000, false) == Do::Unprotect);
    CHECK(k.Step(1016, false) == Do::Kill);
    CHECK(k.Step(1032, true) == Do::Nothing);
    CHECK(k.Step(9000, true) == Do::Nothing);
    CHECK(k.Tries() == 1);
    coop::CopyKill dead;
    CHECK(dead.Step(5, true) == Do::Nothing);
    CHECK(dead.Tries() == 0);
}

TEST(a_copy_that_wont_stay_dead_is_left_alone_after_a_few_kills)
{
    using Do = coop::CopyKill::Do;
    coop::CopyKill k;
    uint32_t now = 0xFFFFF000u;
    for (int i = 0; i < coop::CopyKill::kMaxTries; ++i)
    {
        CHECK(k.Step(now, false) == Do::Unprotect);
        CHECK(k.Step(now + 16, false) == Do::Kill);
        CHECK(k.Step(now + coop::CopyKill::kAgainMs - 1, false) == Do::Nothing);
        now += coop::CopyKill::kAgainMs;
    }
    CHECK(k.Step(now, false) == Do::GiveUp);
    CHECK(k.Step(now + 60000, false) == Do::Nothing);
    CHECK(k.Tries() == coop::CopyKill::kMaxTries);
}

TEST(a_dead_copy_is_brought_back_only_while_the_ai_threads_are_idle)
{
    using Do = coop::CopyRevive::Do;
    coop::CopyRevive r;
    uint32_t now = 0xFFFFF000u;
    CHECK(r.Step(now, false, true, false, false) == Do::Nothing);
    CHECK(r.Step(now + coop::CopyRevive::kFirstAfterMs - 1, false, true, false, false) == Do::Nothing);
    now += coop::CopyRevive::kFirstAfterMs;
    CHECK(r.Step(now, false, true, false, true) == Do::Nothing);
    CHECK(r.Step(now, false, true, true, false) == Do::Nothing);
    CHECK(r.Tries() == 0);
    CHECK(r.Step(now + 16, false, true, false, false) == Do::Resurrect);
    CHECK(r.Tries() == 1);
    CHECK(r.Step(now + 32, false, true, false, false) == Do::Nothing);
}

TEST(a_dead_copy_we_made_is_made_again_not_brought_back)
{
    using Do = coop::CopyRevive::Do;
    coop::CopyRevive r;
    CHECK(r.Step(1000, true, true, false, true) == Do::Nothing);
    CHECK(r.Step(1000 + coop::CopyRevive::kFirstAfterMs, true, true, true, true) == Do::Nothing);
    CHECK(r.Step(1000 + coop::CopyRevive::kFirstAfterMs, true, true, false, true) == Do::Remake);
    CHECK(r.Tries() == 0);
}

TEST(a_copy_that_stays_dead_is_switched_off_after_three_tries)
{
    using Do = coop::CopyRevive::Do;
    coop::CopyRevive r;
    uint32_t now = 1000;
    CHECK(r.Step(now, false, true, false, false) == Do::Nothing);
    now += coop::CopyRevive::kFirstAfterMs;
    for (int i = 0; i < coop::CopyRevive::kMaxTries; ++i)
    {
        CHECK(r.Step(now, false, true, false, false) == Do::Resurrect);
        CHECK(r.Step(now + coop::CopyRevive::kAgainMs - 1, false, true, false, false) == Do::Nothing);
        now += coop::CopyRevive::kAgainMs;
    }
    CHECK(r.Tries() == coop::CopyRevive::kMaxTries);
    CHECK(r.Step(now, false, true, false, true) == Do::SwitchOff);
}

TEST(a_persistent_copy_that_stays_dead_is_left_dead_after_three_tries)
{
    using Do = coop::CopyRevive::Do;
    coop::CopyRevive r;
    uint32_t now = 1000;
    CHECK(r.Step(now, false, false, false, false) == Do::Nothing);
    now += coop::CopyRevive::kFirstAfterMs;
    for (int i = 0; i < coop::CopyRevive::kMaxTries; ++i, now += coop::CopyRevive::kAgainMs)
        CHECK(r.Step(now, false, false, false, false) == Do::Resurrect);
    CHECK(r.Step(now, false, false, false, false) == Do::GiveUp);
    CHECK(r.Step(now + 60000, false, false, false, false) == Do::Nothing);
    CHECK(r.Tries() == coop::CopyRevive::kMaxTries);
}

TEST(parked_copies_are_reused_for_the_same_form_and_never_dead_ones)
{
    coop::ParkedActors p;
    auto any = [](uint32_t) { return true; };
    p.Park(0xFF000010, 0x10CD73, true);
    p.Park(0xFF000011, 0x10CD73, false);
    p.Park(0xFF000012, 0x101440, true);
    p.Park(0xFF000013, 0, true);
    CHECK(p.Size() == 4);
    CHECK(p.Take(0x999999, any) == 0);
    CHECK(p.Take(0, any) == 0);
    CHECK(p.Take(0x10CD73, any) == 0xFF000010);
    CHECK(p.Take(0x10CD73, any) == 0);
    CHECK(p.Take(0x101440, [](uint32_t) { return false; }) == 0);
    CHECK(p.Size() == 3);
    p.Park(0xFF000012, 0x101440, true);
    CHECK(p.Size() == 3);
    p.Prune([](uint32_t id) { return id != 0xFF000011; });
    CHECK(p.Size() == 2);
    CHECK(p.Ids().size() == 2);
    p.Clear();
    CHECK(p.Size() == 0);
}

TEST(npcs_the_host_doesnt_share_are_held)
{
    coop::Holds holds;
    coop::LocalActor ghoul{0xCD767}, shared{0xCD282}, player{0x14}, copy{0xFF000801}, dead{0xCD283}, off{0xCD284},
        away{0xCD768}, unloaded{0xCD769};
    shared.sharedByHost = true;
    player.playerOrStandIn = true;
    copy.ourCopy = true;
    dead.alive = false;
    off.enabled = false;
    away.samePlace = false;
    unloaded.loaded = false;
    std::vector<coop::LocalActor> nearby{ghoul, shared, player, copy, dead, off, away, unloaded};
    coop::Holds::Changes c = holds.Look(nearby, false);
    CHECK(c.start == std::vector<uint32_t>{0xCD767} && c.release.empty());
    CHECK(holds.IsHeld(0xCD767) && holds.Count() == 1);
    CHECK(!holds.IsHeld(0xCD282) && !holds.IsHeld(0x14) && !holds.IsHeld(0xFF000801) && !holds.IsHeld(0xCD283));
    c = holds.Look(nearby, false);
    CHECK(c.start.empty() && c.release.empty());
    nearby[0].sharedByHost = true;
    c = holds.Look(nearby, false);
    CHECK(c.start.empty() && c.release.size() == 1 && c.release[0].ref == 0xCD767 && !holds.IsHeld(0xCD767));
    nearby[0].sharedByHost = false;
    holds.Look(nearby, false);
    c = holds.Look({}, false);
    CHECK(c.release.size() == 1 && c.release[0].ref == 0xCD767 && holds.Count() == 0);
    holds.Look(nearby, false);
    c = holds.Look(nearby, true);
    CHECK(c.release.size() == 1 && c.release[0].ref == 0xCD767 && c.start.empty());
    holds.Look(nearby, false);
    using Released = std::vector<coop::Holds::Released>;
    const Released plain{{0xCD767, false}}, ghost{{0xCD767, true}};
    CHECK(holds.ReleaseAll() == plain && holds.Count() == 0);
    holds.Look(nearby, false);
    holds.NoteGhost(0xCD767, true);
    holds.NoteGhost(0xABCDEF, true);
    c = holds.Look({}, false);
    CHECK(c.release == ghost);
    holds.Look(nearby, false);
    nearby[0].sharedByHost = true;
    CHECK(holds.Look(nearby, false).release == plain);
    nearby[0].sharedByHost = false;
    std::vector<coop::LocalActor> many;
    for (uint32_t i = 1; i <= coop::Holds::kMaxHolds + 10; ++i)
        many.push_back(coop::LocalActor{0x100000 + i});
    CHECK(holds.Look(many, false).start.size() == coop::Holds::kMaxHolds);
}

TEST(far_cells_leave_out_the_hosts_grid_only)
{
    CHECK(coop::InHostGrid(-3, -8, -3, -8, 2));
    CHECK(coop::InHostGrid(-1, -10, -3, -8, 2));
    CHECK(!coop::InHostGrid(0, -10, -3, -8, 2));
    CHECK(!coop::InHostGrid(-3, -5, -3, -8, 2));
    CHECK(coop::InHostGrid(-3, -5, -3, -8, 3));
    CHECK(!coop::InHostGrid(-3, -8, -3, -8, coop::kNoGrid));
    // a friend three cells from the host (the Boomer gate, 2026-12-21: the host in 7, 34, the guard in 8, 31): every
    // cell around them that isn't the host's own is run for them
    std::set<coop::Cell> ours;
    for (int i = 0; i < 20; ++i)
        if (coop::FarPlan p = coop::PlanFarCells(ours, {{1, 8, 31}}, 7, 34, 2, coop::Room::Some); !p.attach.empty())
            ours.insert(p.attach[0]);
    CHECK(ours.size() == 6 && ours.count({8, 31}) && ours.count({7, 30}) && !ours.count({8, 32}));
}

TEST(far_areas_no_one_is_in_go_first_when_memory_is_short)
{
    const coop::Room full = coop::Room::None;
    // a cell two from the friend is kept in case they turn back, but not while a new one is refused for memory
    std::set<coop::Cell> ours{{18, 20}, {20, 20}};
    coop::FarPlan p = coop::PlanFarCells(ours, {{1, 20, 20}}, 0, 0, 2, coop::Room::Some);
    CHECK(p.detach.empty() && p.attach.size() == 1 && !p.memoryFull);
    p = coop::PlanFarCells(ours, {{1, 20, 20}}, 0, 0, 2, full);
    CHECK(p.detach == std::vector<coop::Cell>(1, coop::Cell(18, 20)) && p.attach.empty() && p.memoryFull);
    // nothing new wanted: nothing is let go early
    std::set<coop::Cell> all{{18, 20}};
    for (int x = 19; x <= 21; ++x)
        for (int y = 19; y <= 21; ++y)
            all.insert({x, y});
    p = coop::PlanFarCells(all, {{1, 20, 20}}, 0, 0, 2, full);
    CHECK(p.detach.empty() && !p.memoryFull);
    // the same for an interior a friend left a moment ago
    std::map<uint32_t, uint32_t> inside{{0x106185, 1000}, {0x103DF9, 1000}};
    coop::InteriorPlan q = coop::PlanFarInteriors(inside, {{1, 0x103DF9}}, 0, full, 1500);
    CHECK(q.detach.empty() && !q.memoryFull);
    q = coop::PlanFarInteriors(inside, {{1, 0x103DF9}}, 0, full, 1500, true);   // a far cell was refused
    CHECK(q.detach == std::vector<uint32_t>{0x106185} && !q.memoryFull);
    q = coop::PlanFarInteriors(inside, {{1, 0x153159}}, 0, full, 1500);
    CHECK(q.detach.size() == 2 && q.attach.empty() && q.memoryFull);
}

TEST(other_outdoor_worlds_are_found_by_plugin_and_step)
{
    const std::vector<std::string> order{"FalloutNV.esm", "HonestHearts.esm", "deadmoney.esm", "Some mod.esp"};
    CHECK(coop::FindOtherWorld(0x0010BEEA, order, 1) && coop::FindOtherWorld(0x0013B308, order, 1));
    CHECK(!coop::FindOtherWorld(0x0010BEEA, order, 0));
    CHECK(!coop::FindOtherWorld(0x0012D94D, order, 1) && coop::FindOtherWorld(0x0012D94D, order, 2));
    CHECK(coop::FindOtherWorld(0x00148C05, order, 2) && coop::FindOtherWorld(0x0012A914, order, 2));   // McCarran, the greenhouses
    CHECK(!coop::FindOtherWorld(0x0100683B, order, 2));   // Zion: with the scenes that take both players
    CHECK(coop::FindOtherWorld(0x0100683B, order, 3) && !coop::FindOtherWorld(0x0200683B, order, 3));
    CHECK(!coop::FindOtherWorld(0x02000BAC, order, 2));   // the Villa: with the scenes that take both players
    CHECK(coop::FindOtherWorld(0x02000BAC, order, 3) != nullptr);     // whatever the file's name is spelled like
    CHECK(!coop::FindOtherWorld(0x03000BAC, order, 3) && !coop::FindOtherWorld(0x04000BAC, order, 3));
    CHECK(!coop::FindOtherWorld(0x0016D714, order, 3) && !coop::FindOtherWorld(0, order, 3));   // the Lucky 38; none
}

TEST(second_outdoor_world_is_chosen_and_let_go)
{
    constexpr uint32_t kMojave = 0xDA726, kFreeside = 0x10BEEA, kStrip = 0x13B308;
    auto memory = [](uint32_t freeMb, uint32_t largest = 900) { return coop::FarMemory{true, 1, freeMb, largest, 400}; };
    const std::vector<coop::FriendAway> freeside{{1, kFreeside, 0, 0}}, strip{{1, kStrip, 2, 1}}, nobody;
    {
        coop::OtherWorldRule r;
        CHECK(r.Look(nobody, kMojave, memory(1500), false, 0).space == 0u);
        CHECK(r.Look(freeside, kMojave, {}, false, 0).space == 0u);   // memory not looked at yet
        CHECK(!r.Look(freeside, kMojave, {}, false, 0).memoryFull);
        CHECK(r.Look(freeside, kMojave, memory(1500), false, 0).space == kFreeside);
        CHECK(r.Look(freeside, kMojave, memory(450), false, 500).space == kFreeside);   // running: goes on until there is no room
        CHECK(r.Look(nobody, kMojave, memory(1500), false, 9000).space == kFreeside);   // indoors a moment
        CHECK(r.Look(freeside, kMojave, memory(1500), false, 9500).space == kFreeside);
        CHECK(r.Look(nobody, kMojave, memory(1500), false, 19000).space == kFreeside);
        CHECK(r.Look(nobody, kMojave, memory(1500), false, 19500).space == 0u);
    }
    {   // the friend goes on to the Strip: the old one first, then the new one
        coop::OtherWorldRule r;
        r.Look(freeside, kMojave, memory(1500), false, 0);
        CHECK(r.Look(strip, kMojave, memory(1500), false, 500).space == 0u);
        CHECK(r.Look(strip, kMojave, memory(1500), false, 1000).space == kStrip);
        CHECK(r.Look(strip, kStrip, memory(1500), false, 1500).space == 0u);   // our player comes in
        CHECK(r.Look(strip, kStrip, memory(1500), false, 2000).space == 0u);
    }
    {   // memory: not started under 650 MB, gone at Room::None, then a minute's rest; first to go for far cells
        coop::OtherWorldRule r;
        CHECK(r.Look(freeside, kMojave, memory(640), false, 0).memoryFull);
        CHECK(r.Look(freeside, kMojave, memory(660), false, 500).space == kFreeside);
        coop::OtherWorldRule::Plan p = r.Look(freeside, kMojave, memory(340), false, 1000);
        CHECK(p.space == 0 && p.memoryFull);
        CHECK(r.Look(freeside, kMojave, memory(1500), false, 60000).memoryFull);
        CHECK(r.Look(freeside, kMojave, memory(1500), false, 61000).space == kFreeside);
        CHECK(r.Look(freeside, kMojave, memory(1500), true, 61500).space == 0u);
    }
    // no grid of our player's there: the friend's own cell and those round it, wherever our player's grid is
    std::vector<coop::FriendCell> at{{1, 0, 0}};
    std::set<coop::Cell> ours;
    for (int i = 0; i < 40; ++i)
        for (const coop::Cell& c : coop::PlanFarCells(ours, at, 0, 0, coop::kOtherWorld, coop::Room::Some).attach)
            ours.insert(c);
    CHECK(ours.size() == size_t{9});
}

TEST(far_areas_need_room_to_allocate)
{
    using coop::Room;
    auto room = [](uint32_t free, uint32_t largest, uint32_t reserved) {
        return coop::RoomForMore({true, 1, free, largest, reserved});
    };
    CHECK(coop::RoomForMore({}) == Room::None);   // not looked at yet
    CHECK(room(1940, 1711, 969) == Room::Plenty && room(1316, 1267, 1406) == Room::Plenty);   // measured in the lab
    CHECK(room(700, 600, 900) == Room::Some);     // 3395 MB "used": refused before
    CHECK(room(349, 300, 1400) == Room::None);    // textures can't use what the heap has set aside
    CHECK(room(900, 100, 900) == Room::None);     // in pieces
    CHECK(room(460, 300, 300) == Room::None);
    CHECK(room(1500, 300, 900) == Room::Some);
}

TEST(far_block_is_wider_with_plenty_of_memory)
{
    using coop::Room;
    std::set<coop::Cell> ours;
    auto grow = [&](Room r) {
        for (int i = 0; i < 40; ++i)
        {
            coop::FarPlan p = coop::PlanFarCells(ours, {{1, 20, 20}}, 0, 0, 2, r);
            for (const auto& c : p.detach)
                ours.erase(c);
            for (const auto& c : p.attach)
                ours.insert(c);
        }
        return ours.size();
    };
    CHECK(grow(Room::Some) == 9);
    CHECK(grow(Room::Plenty) == 25);
    CHECK(grow(Room::Some) == 25);   // what is there stays: no going back and forth at the edge
    CHECK(grow(Room::None) == 25);   // and nothing the friend needs is missing
    coop::FarPlan p = coop::PlanFarCells(ours, {{1, 21, 20}}, 0, 0, 2, Room::None);
    CHECK(!p.memoryFull);            // the inner nine around the friend are all there after one step
    ours.erase({21, 21});
    p = coop::PlanFarCells(ours, {{1, 20, 20}}, 0, 0, 2, Room::None);
    CHECK(p.memoryFull && p.detach.size() == 16);   // short of one it needs: the outer ring goes
}

TEST(far_cells_follow_friends)
{
    using coop::Cell;
    std::set<Cell> ours;
    std::vector<coop::FriendCell> friends{{1, 1, -10}};
    for (int i = 0; i < 9; ++i)
    {
        coop::FarPlan p = coop::PlanFarCells(ours, friends, -5, -8, 2, coop::Room::Some);
        CHECK(p.attach.size() == 1 && p.detach.empty());
        ours.insert(p.attach[0]);
    }
    CHECK(ours.size() == 9 && ours.count({0, -11}) && ours.count({2, -9}));
    CHECK(coop::PlanFarCells(ours, friends, -5, -8, 2, coop::Room::Some).attach.empty());
    friends[0].x = 2;
    coop::FarPlan p = coop::PlanFarCells(ours, friends, -5, -8, 2, coop::Room::Some);
    CHECK(p.detach.empty() && p.attach.size() == 1 && p.attach[0].first == 3);
    friends[0].x = 3;
    p = coop::PlanFarCells(ours, friends, -5, -8, 2, coop::Room::Some);
    CHECK(p.detach.size() == 3 && p.detach[0].first == 0);
    p = coop::PlanFarCells(ours, friends, -2, -9, 2, coop::Room::Some);
    for (const Cell& c : p.detach)
        CHECK(coop::InHostGrid(c.first, c.second, -2, -9, 2) || c.first == 0);
    CHECK(p.detach.size() == 3);   // the cells next to the grid (x 1) stay ours
    std::set<Cell> none;
    p = coop::PlanFarCells(none, friends, -5, -8, 2, coop::Room::None);
    CHECK(p.attach.empty() && p.memoryFull);
    p = coop::PlanFarCells(ours, {{1, 1, -10}}, -5, -8, 2, coop::Room::None);
    CHECK(p.detach.empty());
    CHECK(coop::PlanFarCells(none, {{1, -5, -8}}, -5, -8, 2, coop::Room::Some).attach.empty());
    std::vector<coop::FriendCell> four{{4, 20, 20}, {1, 10, 10}, {3, -20, -20}, {2, 15, -15}};
    std::set<Cell> got;
    for (int i = 0; i < 40; ++i)
    {
        coop::FarPlan q = coop::PlanFarCells(got, four, -5, -8, 2, coop::Room::Some);
        if (q.attach.empty())
            break;
        got.insert(q.attach[0]);
    }
    CHECK(got.size() == 27 && !got.count({20, 20}) && got.count({-20, -20}));
}

TEST(textures_are_in_video_memory_only_in_our_borderless_window)
{
    using V = coop::VideoTextures;
    CHECK(coop::KeepInVideoMemory(V::Auto, true, true));
    CHECK(!coop::KeepInVideoMemory(V::Auto, true, false));   // full screen though a window was asked for
    CHECK(!coop::KeepInVideoMemory(V::Auto, false, true) && !coop::KeepInVideoMemory(V::Auto, false, false));
    CHECK(coop::KeepInVideoMemory(V::On, false, false) && !coop::KeepInVideoMemory(V::Off, true, true));   // the player's word
}

TEST(a_graphics_card_short_of_memory_gets_no_more_textures_until_there_is_room)
{
    coop::VideoRoom r;
    CHECK(r.Look(1500, 1244) && !r.Look(1500, 1245) && !r.Look(1500, 989));   // under 256 left; not again before 512
    CHECK(r.Look(1500, 988) && r.Look(1500, 1200) && !r.Look(900, 1200));     // another program took some
}

TEST(a_spell_without_far_areas_is_told_at_its_start_and_end)
{
    using Say = coop::RefusedSpell::Say;
    coop::RefusedSpell s;
    CHECK(s.Look(false, 1000) == Say::Nothing);
    CHECK(s.Look(true, 2000) == Say::Off && s.Look(true, 2500) == Say::Nothing);
    CHECK(s.Look(false, 3000) == Say::Nothing);   // a swing around the limit is one spell
    CHECK(s.Look(true, 4000) == Say::Nothing && s.Look(false, 6999) == Say::Nothing);
    CHECK(s.Look(false, 7000) == Say::OnAgain && s.LastedMs() == 2000 && s.Look(false, 20000) == Say::Nothing);
    CHECK(s.Look(true, 30000) == Say::Off);
}

TEST(far_cells_stay_out_of_the_cell_buffer)
{
    int a, b, c, d;
    int* buffer[5] = {&a, &b, &c, &d, nullptr};
    CHECK(coop::TakeOutOfList(buffer, 5, &b));
    CHECK(buffer[0] == &a && buffer[1] == &c && buffer[2] == &d && buffer[3] == nullptr && buffer[4] == nullptr);
    CHECK(!coop::TakeOutOfList(buffer, 5, &b));
    CHECK(coop::TakeOutOfList(buffer, 5, &a) && buffer[0] == &c);
    int* full[3] = {&a, &b, &c};
    CHECK(coop::TakeOutOfList(full, 3, &c) && full[2] == nullptr && full[1] == &b);
    CHECK(!coop::TakeOutOfList<int*>(nullptr, 3, &a) && !coop::TakeOutOfList(full, 3, static_cast<int*>(nullptr)));
}

TEST(a_grid_cell_is_never_the_one_pushed_out_of_the_cell_buffer)
{
    int grid[3], spare[2];
    auto stays = [&](int* c) { return c >= grid && c < grid + 3; };
    int* slid[5] = {&grid[0], &spare[0], &grid[1], &spare[1], &grid[2]};
    CHECK(coop::FreeTheLastPlace(slid, 5, stays));
    CHECK(slid[0] == &grid[0] && slid[1] == &spare[0] && slid[2] == &grid[1] && slid[3] == &grid[2] && slid[4] == &spare[1]);
    CHECK(coop::FreeTheLastPlace(slid, 5, stays) && slid[4] == &spare[1]);   // an unused one is last: nothing moves
    int* room[4] = {&grid[0], &grid[1], &grid[2], nullptr};
    CHECK(coop::FreeTheLastPlace(room, 4, stays) && room[2] == &grid[2] && !room[3]);
    int* hole[3] = {&grid[0], nullptr, &grid[1]};
    CHECK(coop::FreeTheLastPlace(hole, 3, stays) && hole[1] == &grid[1] && !hole[2]);
    int* full[3] = {&grid[0], &grid[1], &grid[2]};
    CHECK(!coop::FreeTheLastPlace(full, 3, stays) && full[2] == &grid[2]);
    CHECK(coop::FreeTheLastPlace<int*>(nullptr, 3, stays));
}

TEST(far_cells_load_land_only_when_it_isnt_ready)
{
    coop::LandState none;
    CHECK(coop::LandReady(none) && !coop::LandWanted(none) && coop::LandText(none) == "no land");
    coop::LandState bare;
    bare.land = true;
    CHECK(!coop::LandReady(bare) && coop::LandWanted(bare));
    CHECK(coop::LandText(bare) == "not ready (data no, 3D no, collision no, in physics no)");
    coop::LandState unplaced = bare;
    unplaced.data = unplaced.mesh = unplaced.collision = true;
    CHECK(!coop::LandReady(unplaced) && coop::LandWanted(unplaced));
    coop::LandState ready = unplaced;
    ready.placed = true;
    CHECK(coop::LandReady(ready) && !coop::LandWanted(ready));
    CHECK(coop::LandText(ready) == "ready (data yes, 3D yes, collision yes, in physics yes)");
    coop::LandState odd = bare;
    odd.odd = true;
    CHECK(!coop::LandWanted(odd) && coop::LandText(odd).find("not as expected") != std::string::npos);
}

TEST(far_cells_put_back_an_actor_the_game_set_down_next_to_the_host)
{
    auto at = [](uint32_t space, float x, float y) {
        coop::Pose p{};
        p.space = space;
        p.x = x;
        p.y = y;
        return p;
    };
    const uint32_t world = 0xDA726;
    coop::Pose host = at(world, -75182, 13564);
    coop::Pose byFriend = at(world, 96800, 90800);
    // from a far cell onto the host, in one look
    CHECK(coop::JumpedOntoPlayer(byFriend, at(world, -75180, 13560), false, host));
    // from a far interior onto the host
    CHECK(coop::JumpedOntoPlayer(at(0x12345, 100, 100), at(world, -75100, 13600), false, host));
    // still in a far place: the game left it alone
    CHECK(!coop::JumpedOntoPlayer(byFriend, at(world, -75180, 13560), true, host));
    // walked up to the host: not a jump
    CHECK(!coop::JumpedOntoPlayer(at(world, -76000, 13564), at(world, -75300, 13564), false, host));
    // jumped, but not next to the host
    CHECK(!coop::JumpedOntoPlayer(byFriend, at(world, -60000, 13564), false, host));
    // next to the host in another space
    CHECK(!coop::JumpedOntoPlayer(byFriend, at(0x12345, -75182, 13564), false, host));
    // the host is somewhere else by now, and the game sets them down where it did at an earlier arrival
    std::vector<coop::Pose> spots;
    CHECK(!coop::JumpedOntoOldSpot(byFriend, at(world, -75180, 13560), false, spots));
    coop::NoteSetDown(spots, host);
    coop::NoteSetDown(spots, at(0x12345, 100, 100));
    CHECK(coop::JumpedOntoOldSpot(byFriend, at(world, -75180, 13560), false, spots));
    CHECK(coop::JumpedOntoOldSpot(byFriend, at(0x12345, 150, 100), false, spots));
    CHECK(!coop::JumpedOntoOldSpot(byFriend, at(world, -60000, 13564), false, spots));
    CHECK(!coop::JumpedOntoOldSpot(byFriend, at(world, -75180, 13560), true, spots));
    CHECK(!coop::JumpedOntoOldSpot(at(world, -76000, 13564), at(world, -75300, 13564), false, spots));
    // only the last few are kept
    for (size_t i = 0; i < coop::kSetDownKept; ++i)
        coop::NoteSetDown(spots, at(world, 200000, 200000));
    CHECK(spots.size() == coop::kSetDownKept);
    CHECK(!coop::JumpedOntoOldSpot(byFriend, at(world, -75180, 13560), false, spots));
}

TEST(second_world_physics_wait_when_the_speed_changed_within_the_frame)
{
    const float step = 1 / 60.0f;
    CHECK(coop::PhysicsStepFits(step, step, 1));
    CHECK(coop::PhysicsStepFits(3 * step, step, 1));
    CHECK(!coop::PhysicsStepFits(step, step, 0.0001f));                // slowed down after the frame's time was set
    CHECK(coop::PhysicsStepFits(3 * step * 0.0001f, step, 0.0001f));   // the next frame
    CHECK(!coop::PhysicsStepFits(0, step, 1) && !coop::PhysicsStepFits(step, step, 0));
}

TEST(an_npc_the_game_keeps_moving_to_the_host_stays_there)
{
    coop::PutBacks p;
    for (int i = 0; i < coop::kPutBackMost; ++i)
        CHECK(coop::MayPutBack(p, 50000 + i * 40));
    CHECK(!coop::MayPutBack(p, 50300));
    CHECK(!coop::MayPutBack(p, 60000));   // still at it
    CHECK(coop::MayPutBack(p, 70000));    // a later journey
}

TEST(far_cells_look_at_their_land_again_after_1_and_5_seconds)
{
    CHECK(coop::LandLookDue(1000, 0, 1999) == -1 && coop::LandLookDue(1000, 0, 2000) == 0);
    CHECK(coop::LandLookDue(1000, 0, 9000) == 0);
    CHECK(coop::LandLookDue(1000, 1, 5999) == -1 && coop::LandLookDue(1000, 1, 6000) == 1);
    CHECK(coop::LandLookDue(1000, 2, 99999) == -1);
    CHECK(coop::LandLookDue(0xFFFFFF00u, 0, 0xFFFFFF00u + 1000) == 0 && coop::LandLookDue(0xFFFFFF00u, 0, 50) == -1);
}

TEST(a_downed_player_gets_no_death_playback)
{
    CHECK(!coop::vats::DeathPlaybackAllowed(6));
    CHECK(coop::vats::DeathPlaybackAllowed(1) && coop::vats::DeathPlaybackAllowed(2));
    CHECK(coop::vats::DeathPlaybackAllowed(0) && coop::vats::DeathPlaybackAllowed(3) && coop::vats::DeathPlaybackAllowed(-1));
}

TEST(vats_keeps_the_players_own_field_of_view)
{
    CHECK(coop::vats::FovFloor(75.0f) == 75.0f && coop::vats::FovFloor(90.0f) == 90.0f);
    CHECK(coop::vats::FovFloor(10.0f) == 10.0f && coop::vats::FovFloor(170.0f) == 170.0f);
    CHECK(coop::vats::FovFloor(0.0f) == 0.0f && coop::vats::FovFloor(9.9f) == 0.0f && coop::vats::FovFloor(171.0f) == 0.0f);
    CHECK(coop::vats::FovFloor(-75.0f) == 0.0f && coop::vats::FovFloor(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(coop::vats::FovFloor(std::numeric_limits<float>::infinity()) == 0.0f);
    int zeroed = 0;
    for (const coop::vats::GameSetting& setting : coop::vats::kSettings)
    {
        std::string name = setting.name;
        if (name == "fVATSTargetFOVMultNear" || name == "fVATSTargetFOVMultFar")
            zeroed += setting.value == 0.0f;
        if (name == "fVATSTargetSelectCamPanTime" || name == "fVATSCamZoomInTime")
            CHECK(setting.value == 0.25f);
        if (name == "fVATSPlaybackDelay")
            CHECK(setting.value == 0.04f);
    }
    CHECK(zeroed == 2);
}

TEST(friends_face_gets_its_skin_tone_on_each_head_the_game_builds)
{
    using coop::FaceTone;
    FaceTone face;
    CHECK(face.TimeToLook(1000) && !face.TimeToLook(1000 + FaceTone::kLookMs - 1) &&
          face.TimeToLook(1000 + FaceTone::kLookMs));
    CHECK(!face.Check(0, true, 1000));
    CHECK(!face.Check(0x1000, false, 1000));
    CHECK(face.Check(0x1000, true, 1000));
    face.Made(0x1000, 1000);
    CHECK(!face.Check(0x2000, true, 1000 + FaceTone::kSettleMs - 1));
    CHECK(!face.Check(0x2000, true, 1000 + FaceTone::kEveryMs));
    CHECK(!face.Check(0x2000, true, 999999));
    CHECK(face.Check(0x3000, true, 1000000));
    face.Made(0x3000, 1000000);
    CHECK(!face.Check(0x3000, true, 1000000 + FaceTone::kSettleMs));
    CHECK(!face.Check(0x4000, true, 1000000 + FaceTone::kSettleMs + 1));
    CHECK(face.Check(0x4000, true, 1000000 + FaceTone::kEveryMs));
    FaceTone wrap;
    wrap.Made(0x1000, 0xFFFFFFFFu - FaceTone::kEveryMs + 1);
    CHECK(!wrap.Check(0x1000, true, 0xFFFFFFFFu));
    CHECK(!wrap.Check(0x2000, true, 0xFFFFFFFFu));
    CHECK(wrap.Check(0x2000, true, 1));
}

TEST(far_interiors_follow_friends_in_other_interiors)
{
    std::map<uint32_t, uint32_t> ours;
    const uint32_t saloon = 0x106185, doc = 0x103DF9, cave = 0x153159, den = 0x153680;
    coop::InteriorPlan p = coop::PlanFarInteriors(ours, {{1, saloon}}, 0, coop::Room::Some, 1000);
    CHECK(p.attach == std::vector<uint32_t>{saloon} && p.detach.empty());
    ours[saloon] = 1000;
    CHECK(coop::PlanFarInteriors(ours, {{1, saloon}}, 0, coop::Room::Some, 1500).attach.empty());
    CHECK(coop::PlanFarInteriors(ours, {{2, 0}}, 0, coop::Room::Some, 1500).attach.empty());
    CHECK(coop::PlanFarInteriors(ours, {{2, doc}}, doc, coop::Room::Some, 1500).attach.empty());
    p = coop::PlanFarInteriors(ours, {{3, cave}, {2, doc}, {1, saloon}}, 0, coop::Room::Some, 2000);
    CHECK(p.attach == std::vector<uint32_t>{doc});
    ours[doc] = 2000;
    p = coop::PlanFarInteriors(ours, {{3, cave}, {2, doc}, {1, saloon}}, 0, coop::Room::Some, 2500);
    CHECK(p.attach == std::vector<uint32_t>{cave});
    ours[cave] = 2500;
    p = coop::PlanFarInteriors(ours, {{1, saloon}, {2, doc}, {3, cave}, {4, den}}, 0, coop::Room::Some, 3000);
    CHECK(p.attach.empty() && p.detach.empty());
    p = coop::PlanFarInteriors(ours, {{2, doc}, {3, cave}}, 0, coop::Room::Some, 3000 + coop::kFarInteriorKeepMs - 1);
    CHECK(p.detach.empty());
    p = coop::PlanFarInteriors(ours, {{2, doc}, {3, cave}}, 0, coop::Room::Some, 3000 + coop::kFarInteriorKeepMs);
    CHECK(p.detach == std::vector<uint32_t>{saloon});
    ours.erase(saloon);
    p = coop::PlanFarInteriors(ours, {{2, doc}, {3, cave}}, cave, coop::Room::Some, 14000);
    CHECK(p.detach == std::vector<uint32_t>{cave} && p.attach.empty());
    ours.erase(cave);
    p = coop::PlanFarInteriors(ours, {{2, doc}, {4, den}}, 0, coop::Room::None, 15000);
    CHECK(p.attach.empty() && p.memoryFull);
    std::map<uint32_t, uint32_t> wrap{{saloon, 0xFFFFFFF0u}};
    CHECK(coop::PlanFarInteriors(wrap, {}, 0, coop::Room::Some, 100).detach.empty());
}

TEST(host_npcs_in_two_places_reach_friends_with_their_place)
{
    using net::NpcState;
    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    const uint32_t outside = 0xDA726, saloon = 0x106185;
    std::vector<NpcState> npcs{{0x104C80, 1, 2, 3, 0, 0, 0, 65, 65}, {0x104E85, 231, -493, 3456, 0, 0, 0, 90, 90}};
    host.SetNpcs(outside, npcs, {outside, saloon});
    auto spaceOf = [&](uint32_t ref) {
        coop::Pose p;
        auto it = a.Npcs().find(ref);
        return it != a.Npcs().end() && it->second.motion.Sample(GetTickCount(), p) ? p.space : 0u;
    };
    CHECK(RunUntil({&host, &a}, [&] { return spaceOf(0x104C80) == outside && spaceOf(0x104E85) == saloon; }));
    host.SetNpcs(outside, npcs, {saloon, saloon});
    CHECK(RunUntil({&host, &a}, [&] { return spaceOf(0x104C80) == saloon; }, 500));
    host.SetNpcs(outside, npcs);
    CHECK(RunUntil({&host, &a}, [&] { return spaceOf(0x104E85) == outside && spaceOf(0x104C80) == outside; }, 500));
    a.Stop();
    host.Stop();
}

TEST(npc_cap_gives_each_place_its_share)
{
    using coop::NpcCandidate;
    const uint32_t outside = 0xDA726, saloon = 0x106185;
    std::vector<NpcCandidate> all;
    for (int i = 0; i < 30; ++i)
        all.push_back({saloon, false, 10.0f + i});
    for (int i = 0; i < 6; ++i)
        all.push_back({outside, false, 500.0f + i});
    std::vector<size_t> picked = coop::PickNpcs(all, 10);
    CHECK(picked.size() == 10);
    size_t outsideCount = 0;
    for (size_t i : picked)
        outsideCount += all[i].place == outside;
    CHECK(outsideCount == 5);
    CHECK(all[picked[0]].distance == 10.0f || all[picked[0]].distance == 500.0f);
    picked = coop::PickNpcs(all, 20);
    outsideCount = 0;
    for (size_t i : picked)
        outsideCount += all[i].place == outside;
    CHECK(picked.size() == 20 && outsideCount == 6);
    float farthestSaloon = 0;
    for (size_t i : picked)
        if (all[i].place == saloon)
            farthestSaloon = (std::max)(farthestSaloon, all[i].distance);
    CHECK(farthestSaloon == 23.0f);
    std::vector<NpcCandidate> bodies{{saloon, true, 1}, {saloon, false, 900}, {outside, true, 2}};
    picked = coop::PickNpcs(bodies, 2);
    CHECK(picked.size() == 2 && picked[0] == 1 && all.size() == 36);
    CHECK(coop::PickNpcs(bodies, 40).size() == 3);
    CHECK(coop::PickNpcs({}, 40).empty());
}

TEST(items_carry_their_place_and_copies_stay_in_it)
{
    using net::ItemState;
    using net::ItemDrop;
    const uint32_t outside = 0xDA726, saloon = 0x106185;
    ItemStates m;
    ItemState s{0xFF001200, 0x15169, 1, true, 1, 2, 3};
    s.space = saloon;
    m.items.push_back(s);
    Bytes b = Encode(m);
    Reader r(b);
    MsgType t;
    ItemStates out;
    CHECK(r.Type(t) && t == MsgType::ItemStates && Decode(r, out) && out.items.size() == 1 &&
          out.items[0].space == saloon && out.items[0].z == 3);
    Bytes db = Encode(ItemDrop{0x4332, 1, 1, 2, 3, 30, 3, saloon});
    Reader dr(db);
    ItemDrop drop;
    CHECK(dr.Type(t) && Decode(dr, drop) && drop.space == saloon && drop.mods == 3);

    coop::FriendItems items;
    items.SetMyPlace(saloon);
    items.Look({});
    ItemState there{0xFF001201, 0x15169, 1, true, 10, 20, 30};
    there.space = saloon;
    ItemState outdoors{0xFF001202, 0x15169, 1, true, -72000, 2200, 8300};
    outdoors.space = outside;
    ItemState unsaid{0xFF001203, 0x15169, 1, true, 5, 5, 5};
    items.Heard(there);
    items.Heard(outdoors);
    items.Heard(unsaid);
    auto a = items.Look({});
    std::vector<uint32_t> made;
    for (const ItemState& h : a.make)
        made.push_back(h.ref);
    std::sort(made.begin(), made.end());
    CHECK((made == std::vector<uint32_t>{0xFF001201, 0xFF001203}));
    items.Made(0xFF001201, 0xFF000400);
    items.Made(0xFF001203, 0xFF000401);
    items.SetMyPlace(outside);
    a = items.Look({}, false);
    CHECK(a.make.size() == 1 && a.make[0].ref == 0xFF001202);
    coop::FriendItems old;
    old.Look({});
    old.Heard(outdoors);
    old.Heard(there);
    CHECK(old.Look({}).make.size() == 2);

    items.Made(0xFF001202, 0xFF000402);
    coop::LocalItem dropped{0xFF000410, 0x4240, 3, true, 7, 8, 9, true};
    a = items.Look({dropped});
    CHECK(a.drops.size() == 1 && a.drops[0].space == outside && a.drops[0].count == 3);
}

TEST(far_cells_around_a_friend_while_the_host_is_indoors)
{
    using coop::Cell;
    std::set<Cell> ours;
    std::vector<coop::FriendCell> friends{{1, -18, 0}};
    CHECK(coop::PlanFarCells(ours, friends, -18, 0, 2, coop::Room::Some).attach.empty());
    CHECK(!coop::InHostGrid(-18, 0, 0, 0, coop::kNoGrid) && !coop::InHostGrid(0, 0, 0, 0, coop::kNoGrid));
    for (int i = 0; i < 25; ++i)
    {
        coop::FarPlan p = coop::PlanFarCells(ours, friends, 0, 0, coop::kNoGrid, coop::Room::Some);
        CHECK(p.attach.size() == 1 && p.detach.empty());
        if (i == 0)
            CHECK(p.attach[0] == Cell(-18, 0));
        if (i >= 1 && i < 9)
            CHECK(std::abs(p.attach[0].first + 18) <= 1 && std::abs(p.attach[0].second) <= 1);
        ours.insert(p.attach[0]);
    }
    CHECK(ours.size() == 25 && ours.count({-20, -2}) && ours.count({-16, 2}));
    CHECK(coop::PlanFarCells(ours, friends, 0, 0, coop::kNoGrid, coop::Room::Some).attach.empty());
    friends[0].x = -16;
    CHECK(coop::PlanFarCells(ours, friends, 0, 0, coop::kNoGrid, coop::Room::Some).detach.size() == 5);
    std::set<Cell> outside;
    std::vector<coop::FriendCell> away{{1, 1, -10}};
    for (int i = 0; i < 20; ++i)
        if (coop::FarPlan p = coop::PlanFarCells(outside, away, -5, -8, 2, coop::Room::Some); !p.attach.empty())
            outside.insert(p.attach[0]);
    CHECK(outside.size() == 9);
}

TEST(a_friend_asks_where_held_npcs_are_and_the_host_answers)
{
    using net::NpcSpotAsk;
    using net::NpcSpots;
    using net::NpcSpot;
    MsgType t;
    Bytes b = Encode(NpcSpotAsk{{{0x1073E8, 0xDA726, -62254, 12785}, {0x104F03, 0xDA726, 1, 2}}});
    Reader r(b);
    NpcSpotAsk ask;
    CHECK(r.Type(t) && t == MsgType::NpcSpotAsk && Decode(r, ask) && ask.held.size() == 2 &&
          ask.held[0].ref == 0x1073E8 && ask.held[0].space == 0xDA726 && ask.held[0].x == -62254 && ask.held[1].y == 2);
    auto refused = [](const Bytes& bytes, auto& m) { Reader rr(bytes); MsgType tt; return rr.Type(tt) && !Decode(rr, m); };
    CHECK(refused(Encode(NpcSpotAsk{{{0x1073E8}, {0x1073E8}}}), ask));
    CHECK(refused(Encode(NpcSpotAsk{{{0xFF001200}}}), ask));
    CHECK(refused(Encode(NpcSpotAsk{{{0x14}}}), ask));
    CHECK(refused(Encode(NpcSpotAsk{}), ask));
    NpcSpots spots;
    Bytes sb = Encode(NpcSpots{{{0x1073E8, true, 0xDA726, -62254, 12785, 10264, net::kSpotExists | net::kSpotOff}, {0x104F03, false}}});
    Reader sr(sb);
    CHECK(sr.Type(t) && t == MsgType::NpcSpots && Decode(sr, spots) && spots.spots.size() == 2 &&
          spots.spots[0].known && spots.spots[0].space == 0xDA726 && spots.spots[0].y == 12785 && !spots.spots[1].known &&
          spots.spots[0].state == (net::kSpotExists | net::kSpotOff) && spots.spots[1].state == 0);
    CHECK(refused(Encode(NpcSpots{{{0x1073E8, true, 0xDA726, 1, 2, 3, net::kSpotExists}, {0x1073E8, false}}}), spots));
    CHECK(refused(Encode(NpcSpots{{{0x1073E8, true, 0xDA726, 1, 2, 3, 0}}}), spots));
    CHECK(refused(Encode(NpcSpots{{{0x1073E8, false, 0, 0, 0, 0, net::kSpotOff}}}), spots));
    CHECK(refused(Encode(NpcSpots{{{0x1073E8, false, 0, 0, 0, 0, 0x80}}}), spots));
    CHECK(coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotOff | net::kSpotLoaded}));
    CHECK(coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotDead}));
    CHECK(!coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotDead | net::kSpotLoaded | net::kSpotRun}));
    CHECK(coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotDead | net::kSpotLoaded}));   // nobody shares it
    // not in the host's game: gone only when that runs the place, and then said so
    CHECK(coop::GoneForHost({1, false, 0, 0, 0, 0, net::kSpotHereRun}));
    CHECK(!coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotLoaded | net::kSpotHereRun}));
    CHECK(coop::SpotText({1, false, 0, 0, 0, 0, net::kSpotHereRun}) == "not there, though its cell is loaded");
    Bytes hb = Encode(NpcSpots{{{0x1073E8, false, 0, 0, 0, 0, net::kSpotHereRun}}});
    Reader hr(hb);
    CHECK(hr.Type(t) && Decode(hr, spots) && spots.spots[0].state == net::kSpotHereRun && !spots.spots[0].known);
    CHECK(!coop::GoneForHost({1, true, 1, 0, 0, 0, net::kSpotExists}) && !coop::GoneForHost({1, false}));
    CHECK(coop::SpotText({0x1073E8, false}) == "not loaded there (its cell isn't)");
    CHECK(coop::SpotText({0x1073E8, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotOff}) == "switched off, no 3D, not run there");
    CHECK(coop::SpotText({0x1073E8, true, 1, 0, 0, 0, net::kSpotExists | net::kSpotDead | net::kSpotLoaded |
        net::kSpotRun}) == "dead, loaded, run there");

    coop::Coop host, a;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "A"));
    CHECK(RunUntil({&host, &a}, [&] { return a.GetFriendState() == coop::FriendState::Joined; }));
    a.AskNpcSpots({{0x1073E8}, {0xFF001200}, {0x104F03}});
    std::vector<coop::Coop::SpotAskFrom> asks;
    CHECK(RunUntil({&host, &a}, [&] { asks = host.TakeNpcSpotAsks(); return !asks.empty(); }));
    CHECK(asks.size() == 1 && asks[0].playerId == a.MyPlayerId() && asks[0].ask.held.size() == 2);
    host.AnswerNpcSpots(asks[0].playerId, {{0x1073E8, true, 0xDA726, -62254, 12785, 10264, net::kSpotExists | net::kSpotOff}, {0x104F03, false}}, false);
    std::vector<NpcSpot> got;
    CHECK(RunUntil({&host, &a}, [&] { got = a.TakeNpcSpots(); return !got.empty(); }));
    CHECK(got.size() == 2 && got[0].known && got[0].x == -62254 && !got[1].known);
    CHECK(a.TakeMyPlaceRun() == std::optional<bool>(false) && !a.TakeMyPlaceRun());
    a.Stop();
    host.Stop();
}

TEST(a_friend_is_told_when_the_host_doesnt_run_their_area)
{
    using Say = coop::AwayNotice::Say;
    coop::AwayNotice n;
    CHECK(n.Heard(false, 1000, 1) == Say::Nothing);   // just arrived: the host's game may still be loading it
    CHECK(n.Heard(false, 11000, 1) == Say::NotRun);
    CHECK(n.Heard(false, 21000, 1) == Say::Nothing);   // once is enough for two minutes
    CHECK(n.Heard(false, 131000, 1) == Say::NotRun);
    CHECK(n.Heard(true, 141000, 1) == Say::RunAgain && n.Heard(true, 151000, 1) == Say::Nothing);
    CHECK(n.Heard(false, 161000, 1) == Say::Nothing && n.Heard(true, 162000, 1) == Say::Nothing);   // a gap no one saw
    CHECK(n.Heard(false, 171000, 1) == Say::Nothing && n.Heard(false, 181000, 1) == Say::NotRun);
    n.Quiet(200000);
    CHECK(n.Heard(false, 201000, 1) == Say::Nothing);
    n.Quiet(230000);   // no answers any more: forgotten, and said anew at the next place
    CHECK(n.Heard(false, 231000, 1) == Say::Nothing && n.Heard(false, 241000, 1) == Say::NotRun);
    CHECK(n.Heard(false, 241500, 2) == Say::Nothing);   // from one such place to another: sure again, then said there too
    CHECK(n.Heard(false, 251500, 2) == Say::NotRun);
    CHECK(n.Heard(false, 252000, 1) == Say::Nothing && n.Heard(false, 262000, 1) == Say::Nothing);   // back: said a moment ago
    CHECK(n.Heard(false, 262500, 3) == Say::Nothing && n.Heard(true, 264000, 3) == Say::Nothing);   // never said here
}

TEST(chat_history_keeps_the_newest_200_lines)
{
    coop::ChatHistory history;
    for (int i = 0; i < 250; ++i)
        history.Add("line " + std::to_string(i));
    CHECK(history.Size() == coop::ChatHistory::kKeptLines);
    auto shown = history.View();
    CHECK(shown.lines.size() == coop::ChatHistory::kMostShown);
    CHECK(shown.lines.back() == "line 249");
    CHECK(shown.lines.front() == "line 238");
    CHECK(shown.older == 188 && shown.newer == 0);
    history.Scroll(100000);
    shown = history.View();
    CHECK(shown.lines.front() == "line 50");
    CHECK(shown.lines.size() == coop::ChatHistory::kMostShown);
    CHECK(shown.older == 0 && shown.newer == 188);
}

TEST(chat_history_scroll_stays_in_range_and_holds_when_lines_arrive)
{
    coop::ChatHistory empty;
    empty.Scroll(10);
    CHECK(empty.View().lines.empty());
    empty.Add("first");
    CHECK(empty.View().lines.size() == 1);

    coop::ChatHistory history;
    for (int i = 0; i < 40; ++i)
        history.Add("line " + std::to_string(i));
    history.Scroll(-5);
    CHECK(history.View().lines.back() == "line 39");
    history.Scroll(10);
    CHECK(history.View().lines.back() == "line 29");
    history.Add("new one");
    history.Add("new two");
    CHECK(history.View().lines.back() == "line 29");
    CHECK(history.View().newer == 12);
    history.Scroll(-3);
    CHECK(history.View().lines.back() == "line 32");
    history.ResetScroll();
    CHECK(history.View().lines.back() == "new two");

    history.Scroll(100000);
    for (int i = 0; i < 300; ++i)
        history.Add("flood");
    auto shown = history.View();
    CHECK(shown.older == 0 && shown.lines.size() == coop::ChatHistory::kMostShown);

    auto rows = coop::HistoryPanelRows(shown);
    CHECK(rows.size() == coop::ChatHistory::kMostShown + 1);
    CHECK(rows.back().text == "v 188 newer (PgDn)");
    history.ResetScroll();
    rows = coop::HistoryPanelRows(history.View());
    CHECK(rows.size() == coop::ChatHistory::kMostShown + 1);
    CHECK(rows.front().text == "^ 188 older (PgUp)");
    history.Scroll(20);
    rows = coop::HistoryPanelRows(history.View());
    CHECK(rows.size() == coop::kChatPanelMostRows);
    CHECK(rows.front().alpha == 1.0f && rows.back().alpha == 1.0f);
}

TEST(chat_history_view_fits_wrapped_lines_in_its_rows)
{
    coop::ChatHistory history(6, 10);
    history.Add("short one");
    history.Add(std::string(25, 'a'));
    history.Add(std::string(20, 'b'));
    history.Add("short two");
    auto shown = history.View();
    CHECK(shown.lines.size() == 3);
    CHECK(shown.lines.front() == std::string(25, 'a'));
    CHECK(shown.older == 1);

    coop::ChatHistory tight(2, 10);
    tight.Add(std::string(194, 'x'));
    CHECK(tight.View().lines.size() == 1);

    coop::ChatHistory longest;
    for (int i = 0; i < 200; ++i)
        longest.Add(std::string(32, 'n') + ": " + std::string(160, 't'));
    longest.Scroll(50);
    CHECK(coop::HistoryPanelRows(longest.View()).size() <= coop::kChatPanelMostRows);
}

TEST(event_feed_drops_old_lines_and_waits_in_menus)
{
    coop::EventFeed feed;
    feed.SetLineMs(8000);
    CHECK(feed.Update(1000, false).empty());
    feed.Add("a");
    auto one = feed.Update(1000, false);
    CHECK(one.size() == 1 && one[0].alpha == 1.0f);
    CHECK(feed.Update(5000, false).size() == 1);
    CHECK(feed.Update(60000, true).size() == 1);
    feed.Add("b");
    auto two = feed.Update(63000, false);
    CHECK(two.size() == 2 && two[0].alpha > 0 && two[0].alpha < 1 && two[1].alpha == 1.0f);
    two = feed.Update(65000, false);
    CHECK(two.size() == 1 && two[0].text == "b");
    feed.Clear();
    CHECK(feed.Update(65000, false).empty());

    for (const char* line : {"1", "2", "3", "4", "5"})
        feed.Add(line);
    auto lines = feed.Update(65100, false);
    CHECK(lines.size() == coop::EventFeed::kMostLines);
    CHECK(lines.front().text == "2" && lines.back().text == "5");

    feed.Clear();
    uint32_t aboutToWrap = 0xFFFFFF00u;
    feed.Update(aboutToWrap, false);
    feed.Add("wraps");
    CHECK(feed.Update(aboutToWrap + 1000, false).size() == 1);
    CHECK(feed.Update(aboutToWrap + 9000, false).empty());
}

TEST(chat_popup_stays_long_enough_to_read)
{
    CHECK(coop::ChatPopupMs(0) == 4000);
    CHECK(coop::ChatPopupMs(20) == 5400);
    CHECK(coop::ChatPopupMs(160) == 12000);
    CHECK(coop::ChatPopupMs(100000) == 12000);

    coop::EventFeed feed;
    feed.SetLineMs(5000);
    feed.Update(0, false);
    feed.Add("Sam: hi", coop::ChatPopupMs(2));
    feed.Add("* Sam is down");
    feed.Add("Sam: " + std::string(160, 'a'), coop::ChatPopupMs(160));
    CHECK(feed.Update(5500, false).size() == 1);
    CHECK(feed.Update(11000, false).size() == 1);
    CHECK(feed.Update(12000, false).empty());

    feed.SetLineMs(30000);
    feed.Add("Sam: ok", coop::ChatPopupMs(2));
    CHECK(feed.Update(40000, false).size() == 1);
    CHECK(feed.Update(42001, false).empty());

    feed.Add("Sam: <b>{x}</b> & more");
    auto shown = feed.Update(42001, false);
    CHECK(shown.size() == 1 && shown[0].text == "Sam: (b)(x)(/b) + more");
}

namespace
{
    using Roster = std::vector<coop::PartyWatch::Member>;
    coop::PartyWatch::Member Up(uint8_t id, const std::string& name) { return {id, name, true, false}; }
    coop::PartyWatch::Member Down(uint8_t id, const std::string& name) { return {id, name, true, true}; }

    void SettleWatch(coop::PartyWatch& watch, uint32_t& now, const Roster& roster)
    {
        watch.Observe(now, true, roster);
        now += coop::PartyWatch::kQuietMs;
        watch.Observe(now, true, roster);
    }

    std::vector<std::string> HoldWatch(coop::PartyWatch& watch, uint32_t& now, const Roster& roster)
    {
        watch.Observe(now, true, roster);
        now += coop::PartyWatch::kHoldStateMs;
        return watch.Observe(now, true, roster);
    }
}

TEST(party_watch_is_quiet_for_the_first_roster)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), Down(1, "Ann")}).empty());
    now += 2500;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), Down(1, "Ann"), Up(2, "Bo")}).empty());
    now += 8000;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), Down(1, "Ann"), Up(2, "Bo")}).empty());
    now += 3000;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), Down(1, "Ann"), Up(2, "Bo")}).empty());
    now += 1000;
    auto lines = watch.Observe(now, true, {Up(0, "Host"), Down(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Bo left");
}

TEST(party_watch_reports_down_then_revived_once)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Up(1, "Ann")});
    auto lines = HoldWatch(watch, now, {Down(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann is down");
    now += 1000;
    CHECK(watch.Observe(now, true, {Down(1, "Ann")}).empty());
    now += 6000;
    lines = HoldWatch(watch, now, {Up(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann was revived");
    now += 1000;
    CHECK(watch.Observe(now, true, {Up(1, "Ann")}).empty());
    now += coop::PartyWatch::kRepeatMs;
    lines = HoldWatch(watch, now, {Down(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann is down");
    lines = HoldWatch(watch, now, {Up(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann was revived");
    lines = HoldWatch(watch, now, {Down(1, "Ann")});
    CHECK(lines.empty());
}

TEST(party_watch_ignores_a_flicker_shorter_than_the_hold)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Up(1, "Ann")});
    CHECK(watch.Observe(now, true, {Down(1, "Ann")}).empty());
    now += coop::PartyWatch::kHoldStateMs - 100;
    CHECK(watch.Observe(now, true, {Down(1, "Ann")}).empty());
    now += 50;
    CHECK(watch.Observe(now, true, {Up(1, "Ann")}).empty());
    now += 1000;
    CHECK(watch.Observe(now, true, {Up(1, "Ann")}).empty());
    SettleWatch(watch, now, {Up(1, "Ann"), {2, "Bo", false, false}});
    now += coop::PartyWatch::kJoinNameMs;
    watch.Observe(now, true, {Up(1, "Ann"), {2, "Bo", false, false}});
    CHECK(HoldWatch(watch, now, {Up(1, "Ann"), Down(2, "Bo")}).empty());
}

TEST(party_watch_is_muted_after_game_over_until_a_load)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Down(1, "Ann")});
    watch.Mute();
    now += 6000;
    CHECK(HoldWatch(watch, now, {Up(1, "Ann")}).empty());
    now += 60000;
    CHECK(HoldWatch(watch, now, {Down(1, "Ann")}).empty());
    watch.Rebaseline(now);
    CHECK(watch.Observe(now, true, {Up(1, "Ann")}).empty());
    now += coop::PartyWatch::kQuietMs - 1;
    CHECK(HoldWatch(watch, now, {Down(1, "Ann")}).empty());
    now += 6000;
    auto lines = HoldWatch(watch, now, {Up(1, "Ann")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann was revived");
}

TEST(party_watch_says_nothing_when_the_session_ends)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Up(0, "Host"), Up(1, "Ann")});
    CHECK(watch.InSession());
    now += 100;
    CHECK(watch.Observe(now, false, {}).empty());
    CHECK(!watch.InSession());
    now += 100;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), Up(1, "Ann"), Up(2, "Bo")}).empty());
    now += 1000;
    CHECK(watch.Observe(now, true, {Up(0, "Host")}).empty());
    SettleWatch(watch, now, {Up(0, "Host"), Up(1, "Ann")});
    watch.Forget();
    CHECK(!watch.InSession());
    CHECK(watch.Observe(now, true, {Up(0, "Host")}).empty());
}

TEST(party_watch_names_a_leaver_after_the_roster_entry_is_gone)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Up(1, "Courier"), Up(2, "Bo")});
    now += 100;
    watch.Observe(now, true, {Up(1, "Ann"), Up(2, "Bo")});
    now += 100;
    auto lines = watch.Observe(now, true, {Up(2, "Bo")});
    CHECK(lines.size() == 1 && lines[0] == "* Ann left");
    now += 100;
    CHECK(watch.Observe(now, true, {Up(2, "Bo")}).empty());
    CHECK(watch.Observe(now, true, {{1, "", false, false}, Up(2, "Bo")}).empty());
    now += coop::PartyWatch::kJoinNameMs;
    CHECK(watch.Observe(now, true, {{1, "", false, false}, Up(2, "Bo")}).empty());
}

TEST(party_watch_uses_the_character_name_in_join_lines)
{
    coop::PartyWatch watch;
    uint32_t now = 1000;
    SettleWatch(watch, now, {Up(0, "Host")});
    CHECK(watch.Observe(now, true, {Up(0, "Host"), {3, "SteamName", false, false}}).empty());
    now += coop::PartyWatch::kJoinNameMs - 1;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), {3, "Sam", false, false}}).empty());
    now += 1;
    auto lines = watch.Observe(now, true, {Up(0, "Host"), {3, "Sam", false, false}});
    CHECK(lines.size() == 1 && lines[0] == "* Sam joined");

    CHECK(watch.Observe(now, true, {Up(0, "Host"), {3, "Sam", false, false}, Up(4, "Quick")}).empty());
    now += 100;
    CHECK(watch.Observe(now, true, {Up(0, "Host"), {3, "Sam", false, false}}).empty());
}

TEST(feed_names_cant_start_tags)
{
    CHECK(coop::CleanFeedText("<b>{Sam}&co") == "(b)(Sam)+co");
    CHECK(coop::CleanFeedText("plain 'name' 100%") == "plain 'name' 100%");
    CHECK(coop::CleanFeedText("two\nlines") == "two lines");
    coop::ChatHistory history;
    history.Add("<Sam>: {hi}");
    CHECK(history.View().lines[0] == "(Sam): (hi)");
    coop::EventFeed feed;
    feed.Add("* <Sam> is down");
    CHECK(feed.Update(1, false)[0].text == "* (Sam) is down");
}

TEST(chat_panel_stays_on_the_screen)
{
    coop::FeedCorner corner = coop::PlaceFeed(98, 30, 1000, 500, 200, 100, true);
    CHECK(corner.left == 780 && corner.top == 150);
    corner = coop::PlaceFeed(70, 30, 1000, 500, 200, 100, true);
    CHECK(corner.left == 500);
    corner = coop::PlaceFeed(70, 30, 1000, 500, 200, 100, false);
    CHECK(corner.left == 700);
    corner = coop::PlaceFeed(100, 100, 1000, 500, 200, 100, false);
    CHECK(corner.left == 792 && corner.top == 392);
    corner = coop::PlaceFeed(0, 0, 1000, 500, 200, 100, true);
    CHECK(corner.left == 8 && corner.top == 8);
    corner = coop::PlaceFeed(50, 50, 100, 50, 200, 100, true);
    CHECK(corner.left == 8 && corner.top == 8);
}

TEST(chat_panel_fits_its_history_to_its_size_and_width)
{
    CHECK(coop::ChatPanelRows(65) == coop::ChatHistory::kRows);
    CHECK(coop::ChatPanelCharsPerRow(500, 65) == coop::ChatHistory::kCharsPerRow);
    CHECK(coop::ChatPanelRows(130) == 8);
    CHECK(coop::ChatPanelCharsPerRow(250, 65) == 24);
    CHECK(coop::ChatPanelCharsPerRow(500, 130) == 24);
    CHECK(coop::ChatPanelRows(150) >= 4 && coop::ChatPanelRows(40) <= 24);
    CHECK(coop::ChatPanelCharsPerRow(200, 150) >= 10);

    coop::ChatHistory history;
    for (int i = 0; i < 30; ++i)
        history.Add(std::string(30, 'x'));
    CHECK(history.View().lines.size() == coop::ChatHistory::kMostShown);
    history.SetShape(coop::ChatPanelRows(130), coop::ChatPanelCharsPerRow(250, 65));
    CHECK(history.View().lines.size() == 4);
    history.Scroll(100000);
    CHECK(history.View().older == 0 && history.View().lines.size() == 4);
    history.SetShape(coop::ChatPanelRows(65), coop::ChatPanelCharsPerRow(500, 65));
    CHECK(history.View().older == 0 && history.View().lines.size() == coop::ChatHistory::kMostShown);
}

TEST(chat_panel_preview_is_as_big_as_the_panel_gets)
{
    auto preview = coop::ChatPanelPreview();
    CHECK(preview.size() == coop::ChatHistory::kMostShown);
    CHECK(preview.size() <= coop::kChatPanelMostRows);
    for (const coop::ChatPanelRow& row : preview)
        CHECK(row.text == coop::CleanFeedText(row.text) && row.alpha == 1.0f);
}

static const char kFreshRtmIni[] =
    "[Main]\r\n; Hardcore needs don't update in MenuMode\r\nbNoHardcoreInMenus=1\r\n\r\n"
    "[Menus]\r\n; Dialogue pauses the game\r\nbPauseDialogue=1\r\n\r\nbPausePipBoy=0\r\nbPauseVATS=0\r\n"
    "; Terminal menu pauses the game\r\nbPauseComputerMenu=1\r\nbPauseCompanionWheel=0\r\n\r\n"
    "[Backgrounds]\r\nbBlurBackgroundContainers=1\r\n";

TEST(rtm_fresh_install_pauses_conversations_and_terminals)
{
    std::vector<std::string> on = coop::RtmPausingMenus(kFreshRtmIni);
    CHECK((on == std::vector<std::string>{"bPauseComputerMenu", "bPauseDialogue"}));
    CHECK(coop::RtmMenusInWords(on) == "terminals and conversations");
}

TEST(rtm_fix_turns_off_only_the_pausing_keys)
{
    const std::string fixed = coop::RtmTurnOffPausing(kFreshRtmIni);
    std::string expected = kFreshRtmIni;
    expected.replace(expected.find("bPauseDialogue=1"), 16, "bPauseDialogue=0");
    expected.replace(expected.find("bPauseComputerMenu=1"), 20, "bPauseComputerMenu=0");
    CHECK(fixed == expected);
    CHECK(coop::RtmPausingMenus(fixed).empty());
    CHECK(coop::RtmTurnOffPausing(fixed) == fixed);
}

TEST(rtm_ini_read_as_real_time_menus_reads_it)
{
    const char* ini = "\xEF\xBB\xBF[ menus ]\nBPAUSEVATS = true \nbPauseBarter=On\nbPausePipBoy=yes\n"
        "bPauseContainers=off\nbPauseDialogue=1\nbPauseDialogue=0\nbPauseRecipeMenu=\nbPauseLockPickMenu=2\n"
        ";bPauseComputerMenu=1\n[Other]\nbPauseServiceRepair=1";
    CHECK((coop::RtmPausingMenus(ini) == std::vector<std::string>{"bPauseBarter", "bPausePipBoy", "bPauseVATS"}));
    CHECK(coop::RtmTurnOffPausing(ini) == "\xEF\xBB\xBF[ menus ]\nBPAUSEVATS = 0 \nbPauseBarter=0\nbPausePipBoy=0\n"
        "bPauseContainers=off\nbPauseDialogue=0\nbPauseDialogue=0\nbPauseRecipeMenu=\nbPauseLockPickMenu=2\n"
        ";bPauseComputerMenu=1\n[Other]\nbPauseServiceRepair=1");
    CHECK(coop::RtmPausingMenus("").empty());
    CHECK(coop::RtmTurnOffPausing("").empty());
    CHECK(coop::RtmMenusInWords({"bPausePipBoy", "bPauseBarter", "bPauseVATS"}) == "the Pip-Boy, trading and VATS");
}

// ---- "mark this"

namespace
{
    // One player's marks, joined to the others by hand-carried messages: 0 is the host.
    struct MarkSide
    {
        coop::Marks marks;
        uint8_t id = 0;
        bool inGame = true;
        std::vector<uint8_t> others;
        std::vector<std::string> notices;
        std::vector<coop::MarkSave> saves;
        std::vector<coop::MarkNote> notes;
        coop::Marks::Around At(uint32_t now) const
        {
            static const char* const kNames[] = {"Hal", "Ann", "Bob"};
            return {now, id == 0, inGame, id, others, [](uint8_t p) { return std::string(kNames[p]); }};
        }
        bool Said(const std::string& part) const
        {
            for (const std::string& n : notices)
                if (n.find(part) != std::string::npos)
                    return true;
            return false;
        }
    };

    void MarkTick(std::vector<MarkSide*> sides, uint32_t now, bool carry = true, bool write = true)
    {
        for (MarkSide* s : sides)
            s->marks.Update(s->At(now));
        for (int round = 0; carry && round < 3; ++round)
            for (MarkSide* from : sides)
                for (net::Mark m : from->marks.TakeMessages())
                    for (MarkSide* to : sides)
                        if (to != from && (from->id == 0 || to->id == 0 || m.kind == net::MarkKind::Saved ||
                                m.kind == net::MarkKind::Note))
                            to->marks.Heard(to->At(now), m);
        for (MarkSide* s : sides)
        {
            for (auto& n : s->marks.TakeNotices()) s->notices.push_back(n);
            for (auto& n : s->marks.TakeNotes()) s->notes.push_back(n);
            for (auto& save : s->marks.TakeSaves())
            {
                s->saves.push_back(save);
                if (write)
                    s->marks.Saved(s->At(now), save.id, true, "");
            }
        }
    }

    void MarkRun(std::vector<MarkSide*> sides, uint32_t from, uint32_t to)
    {
        for (uint32_t t = from; t <= to; t += 250)
            MarkTick(sides, t);
    }
}

TEST(mark_message_round_trips_and_rejects_bad_values)
{
    net::Mark good{net::MarkKind::Start, 1, 0xABCD1234, 0x55, 7, 1500, true, "a <note>"};
    auto decode = [](const Bytes& b, net::Mark& out) {
        Reader r(b);
        MsgType t;
        return r.Type(t) && t == MsgType::Mark && Decode(r, out);
    };
    net::Mark m;
    CHECK(decode(Encode(good), m));
    CHECK(m.kind == good.kind && m.player == 1 && m.id == good.id && m.press == 0x55 && m.number == 7 && m.agoMs == 1500 &&
        m.ok && m.text == "a (note)");
    net::Mark bad = good;
    bad.id = 0;
    CHECK(!decode(Encode(bad), m));
    bad = good;
    bad.press = 0;
    CHECK(!decode(Encode(bad), m));
    bad = good;
    bad.kind = static_cast<net::MarkKind>(9);
    CHECK(!decode(Encode(bad), m));
    bad = good;
    bad.kind = net::MarkKind::Note;
    bad.text = " ";
    CHECK(!decode(Encode(bad), m));
    Bytes cut = Encode(good);
    cut.pop_back();
    CHECK(!decode(cut, m));
    bad = good;
    bad.agoMs = 0xFFFFFFFF;
    CHECK(decode(Encode(bad), m) && m.agoMs == net::kMaxMarkAgoMs);
}

TEST(mark_by_either_player_is_on_both_pcs)
{
    MarkSide host, ann;
    host.others = {1};
    ann.id = 1;
    ann.others = {0};
    std::vector<MarkSide*> all{&host, &ann};
    ann.marks.Press(ann.At(1000000), 400, 0xA1);
    MarkRun(all, 1000000, 1000500);
    CHECK(host.Said("Ann marked 1: saving the last 3 minutes on both PCs"));
    CHECK(ann.Said("Marked 1: saving the last 3 minutes on both PCs"));
    CHECK(host.saves.empty());
    MarkRun(all, 1000750, 1021000);
    CHECK(host.saves.size() == 1 && ann.saves.size() == 1 && host.saves[0].id == 0xA1 && ann.saves[0].id == 0xA1);
    CHECK(host.saves[0].by == 1 && !host.saves[0].alone && host.saves[0].at == 1000000 - 400);
    CHECK(host.saves[0].from == host.saves[0].at - coop::kMarkKeepBeforeMs && host.saves[0].to == host.saves[0].at + coop::kMarkKeepAfterMs);
    CHECK(host.Said("Mark 1 saved") && ann.Said("Mark 1 saved") && !host.Said("saved here"));

    host.marks.Press(host.At(1030000), 0, 0xB2);
    MarkRun(all, 1030000, 1052000);
    CHECK(host.Said("Marked 2:") && ann.Said("Hal marked 2:") && ann.saves.size() == 2 && ann.saves[1].id == 0xB2);
}

TEST(mark_pressed_again_joins_the_running_one)
{
    MarkSide host, ann;
    host.others = {1};
    ann.id = 1;
    ann.others = {0};
    std::vector<MarkSide*> all{&host, &ann};
    host.marks.Press(host.At(1000), 0, 0xA1);
    host.marks.Press(host.At(1200), 0, 0xA2);   // a bounce: nothing
    MarkRun(all, 1250, 10000);
    ann.marks.Press(ann.At(10100), 0, 0xA3);
    MarkRun(all, 10250, 22000);
    CHECK(host.saves.empty() && ann.saves.empty());   // the second press keeps 20 s after itself
    CHECK(host.Said("Ann pressed it too: mark 1 is still saving") && ann.Said("Mark 1 is still saving"));
    MarkRun(all, 22250, 31000);
    CHECK(host.saves.size() == 1 && ann.saves.size() == 1 && host.saves[0].presses.size() == 2 && ann.saves[0].presses.size() == 2);
    CHECK(host.marks.LastNumber() == 1 && ann.marks.LastNumber() == 1);

    for (uint32_t t = 100000; t < 170000; t += 5000)   // never past the longest a mark gets
    {
        host.marks.Press(host.At(t), 0, 0x1000 + t);
        MarkRun(all, t, t + 4750);
    }
    CHECK(host.saves.size() == 2 && host.saves[1].to == 100000 + coop::kMarkLongestMs && ann.saves[1].to == host.saves[1].to);
}

TEST(mark_alone_when_the_other_pc_cannot_be_reached)
{
    MarkSide alone;
    alone.inGame = false;
    alone.id = 0;
    alone.marks.SetLastNumber(4);
    alone.marks.Press(alone.At(50000), 0, 0xC1);
    MarkRun({&alone}, 50000, 71000);
    CHECK(alone.Said("Marked 5: saving the last 3 minutes on this PC") && alone.Said("Mark 5 saved on this PC"));
    CHECK(alone.saves.size() == 1 && alone.saves[0].alone && alone.marks.TakeMessages().empty());

    // the host's game stands still (loading): the friend marks alone, and it's shared once the host answers
    MarkSide host, ann;
    host.others = {1};
    host.marks.SetLastNumber(8);
    ann.id = 1;
    ann.others = {0};
    ann.marks.Press(ann.At(100000), 0, 0xC2);
    std::vector<net::Mark> waiting = ann.marks.TakeMessages();
    CHECK(waiting.size() == 1 && waiting[0].kind == net::MarkKind::Press);
    for (uint32_t t = 100000; t <= 106000; t += 250)
        MarkTick({&ann}, t, false);
    CHECK(ann.Said("Marked 1 on this PC only: no answer from Hal's PC") && ann.marks.Running());
    host.marks.Heard(host.At(107000), waiting[0]);
    MarkRun({&host, &ann}, 107000, 128000);
    CHECK(ann.Said("Mark 9 is on both PCs after all") && host.saves.size() == 1 && host.saves[0].id == 0xC2);
    CHECK(ann.saves.size() == 1 && ann.saves[0].id == 0xC2 && ann.saves[0].number == 9 && !ann.saves[0].alone);
    CHECK(ann.Said("Mark 9 saved") && host.Said("Mark 9 saved"));
}

TEST(mark_says_plainly_what_failed)
{
    MarkSide host, ann;
    host.others = {1};
    ann.id = 1;
    ann.others = {0};
    host.marks.Press(host.At(1000), 0, 0xD1);
    for (uint32_t t = 1000; t <= 21250; t += 250)
        MarkTick({&host, &ann}, t, true, false);
    CHECK(host.saves.size() == 1 && ann.saves.size() == 1);
    host.marks.Saved(host.At(21500), 0xD1, true, "");
    ann.marks.Saved(ann.At(21500), 0xD1, false, "the disk is full, error 112");
    MarkRun({&host, &ann}, 21500, 22000);
    CHECK(host.Said("Mark 1 saved here, but not on Ann's PC (the disk is full, error 112)"));
    CHECK(ann.Said("Mark 1 NOT saved here (the disk is full, error 112)"));

    // no answer at all, then a late one
    host.marks.Press(host.At(60000), 0, 0xD2);
    for (uint32_t t = 60000; t <= 101000; t += 250)
        MarkTick({&host}, t, false);
    CHECK(host.Said("Mark 2 saved here; no answer from Ann's PC"));
    host.marks.Heard(host.At(102000), {net::MarkKind::Saved, 1, 0xD2, 0xD2, 2, 0, true, ""});
    MarkTick({&host}, 102000, false);
    CHECK(host.Said("Mark 2 is saved on Ann's PC too"));
}

TEST(mark_notes_go_to_both_pcs_and_are_never_needed)
{
    MarkSide host, ann;
    host.others = {1};
    ann.id = 1;
    ann.others = {0};
    std::vector<MarkSide*> all{&host, &ann};
    CHECK(ann.marks.NoteFor(1000) == 0);
    ann.marks.Press(ann.At(1000), 0, 0xE1);
    MarkRun(all, 1000, 2000);
    CHECK(ann.marks.NoteFor(2000) == 1 && host.marks.NoteFor(2000) == 0);   // the one who pressed is asked
    ann.marks.AddNote(ann.At(2000), "he said it <twice>");
    MarkRun(all, 2250, 2500);
    CHECK(ann.notes.size() == 1 && host.notes.size() == 1 && host.notes[0].player == 1 && host.notes[0].id == 0xE1 &&
        host.notes[0].number == 1 && host.notes[0].text == "he said it (twice)");
    CHECK(ann.marks.NoteFor(2500) == 0);   // the next line is chat again
    MarkRun(all, 2750, 30000);
    ann.marks.Press(ann.At(30000), 0, 0xE2);
    MarkRun(all, 30000, 31000);
    CHECK(ann.marks.NoteFor(31000) == 2);
    ann.marks.SkipNote();
    CHECK(ann.marks.NoteFor(31000) == 0);
    host.marks.Press(host.At(60000), 0, 0xE3);
    CHECK(host.marks.NoteFor(60000 + coop::kMarkNoteMs + 1) == 0);
}

TEST(marks_the_game_makes_itself_are_quiet_until_someone_presses)
{
    MarkSide host, ann;
    host.others = {1};
    ann.id = 1;
    ann.others = {0};
    std::vector<MarkSide*> all{&host, &ann};
    CHECK(ann.marks.Auto(ann.At(200000), "sync", 0, 0xF1));
    MarkRun(all, 200000, 222000);
    CHECK(host.notices.empty() && ann.notices.empty());
    CHECK(host.saves.size() == 1 && ann.saves.size() == 1 && host.saves[0].id == 0xF1 && ann.saves[0].id == 0xF1);
    CHECK(host.saves[0].number == 0 && host.saves[0].reason == "sync" && ann.saves[0].reason == "sync" && !ann.saves[0].alone);
    CHECK(ann.marks.LastNumber() == 0 && ann.marks.NoteFor(210000) == 0);
    CHECK(!ann.marks.Auto(ann.At(230000), "sync", 0, 0xF2));   // too soon after the last

    CHECK(host.marks.Auto(host.At(400000), "sync", 0, 0xF3));
    MarkRun(all, 400000, 405000);
    CHECK(host.notices.empty() && ann.notices.empty());
    ann.marks.Press(ann.At(405000), 0, 0xF4);   // the same moment, by a player: a real mark, on both
    MarkRun(all, 405000, 427000);
    CHECK(ann.Said("Marked 1: saving") && host.Said("Ann marked 1: saving") && ann.Said("Mark 1 saved") && host.Said("Mark 1 saved"));
    CHECK(host.saves.size() == 2 && ann.saves.size() == 2 && ann.saves[1].id == 0xF3 && ann.saves[1].number == 1 &&
        ann.saves[1].reason.empty() && host.saves[1].reason.empty() && ann.saves[1].to == ann.saves[1].at + 5000 + coop::kMarkKeepAfterMs);

    int made = 0;
    for (uint32_t t = 1000000; t < 5000000; t += 130000)   // one sitting makes only so many
    {
        made += host.marks.Auto(host.At(t), "sync", 0, 0x100 + t);
        MarkRun(all, t, t + 21000);
    }
    CHECK(made == coop::kMaxAutoMarks - 1);

    MarkSide lone;   // no answer: kept here, still quiet
    lone.id = 1;
    lone.others = {0};
    CHECK(lone.marks.Auto(lone.At(1000), "freeze", 500, 0xF5));
    for (uint32_t t = 1000; t < 30000; t += 250)
        MarkTick({&lone}, t, false);
    CHECK(lone.notices.empty() && lone.saves.size() == 1 && lone.saves[0].alone && lone.saves[0].reason == "freeze" && lone.saves[0].at == 500);
}

TEST(marks_and_the_clock_go_through_the_session)
{
    coop::Coop host, a, b;
    CHECK(host.Host(kTestPort, "Host"));
    CHECK(a.Join("127.0.0.1", kTestPort, "Ann"));
    CHECK(b.Join("127.0.0.1", kTestPort, "Bob"));
    CHECK(RunUntil({&host, &a, &b}, [&] {
        return a.GetFriendState() == coop::FriendState::Joined && b.GetFriendState() == coop::FriendState::Joined &&
            a.Clock().Known();
    }));
    CHECK(std::llabs(a.Clock().OffsetMs()) < 100 && !host.Clock().Known());
    std::vector<net::Mark> atHost, atAnn, atBob;
    auto drain = [&] {
        for (auto& m : host.TakeMarkMessages()) atHost.push_back(m);
        for (auto& m : a.TakeMarkMessages()) atAnn.push_back(m);
        for (auto& m : b.TakeMarkMessages()) atBob.push_back(m);
    };
    a.SendMark({net::MarkKind::Start, 0, 1, 1, 1, 0, false, ""});   // not a friend's to say
    a.SendMark({net::MarkKind::Press, 77, 5, 5, 0, 10, false, ""});
    a.SendMark({net::MarkKind::Note, 77, 5, 5, 1, 0, false, "look"});
    CHECK(RunUntil({&host, &a, &b}, [&] { drain(); return atHost.size() >= 2 && !atBob.empty(); }));
    CHECK(atHost.size() == 2 && atHost[0].kind == net::MarkKind::Press && atHost[0].player == a.MyPlayerId());
    CHECK(atBob.size() == 1 && atBob[0].kind == net::MarkKind::Note && atBob[0].player == a.MyPlayerId() && atBob[0].text == "look");
    host.SendMark({net::MarkKind::Start, a.MyPlayerId(), 5, 5, 1, 10, false, ""});
    CHECK(RunUntil({&host, &a, &b}, [&] { drain(); return !atAnn.empty() && atBob.size() == 2; }));
    CHECK(atAnn[0].kind == net::MarkKind::Start && atAnn[0].number == 1);
}

TEST(shared_clock_trusts_the_shortest_trip)
{
    coop::SharedClock c;
    CHECK(!c.Known() && c.OffsetMs() == 0);
    CHECK(c.Add(1000000, 1000000 - 52800 + 200, 1000300));   // a slow answer: 150 ms out
    CHECK(c.Known() && c.OffsetMs() == -52750 && c.TripMs() == 300);
    CHECK(c.Add(2000000, 2000000 - 52800 + 5, 2000010));
    CHECK(c.OffsetMs() == -52800 && c.TripMs() == 10);
    CHECK(!c.Add(500, 400, 100));   // answered before it was asked
    for (int i = 0; i < 8; ++i)   // a clock that was set: the old measures are forgotten
        c.Add(3000000 + i, 3000000 + i + 20, 3000040 + i);
    CHECK(c.OffsetMs() == 0);
}

TEST(mark_lines_keep_no_names_chat_or_addresses)
{
    using coop::ScrubLine;
    const coop::ScrubNames names{{"Ann", "player 1"}, {"Big Hal", "host"}, {"Player", "host"}, {"X", "host"}};
    CHECK(ScrubLine("21:03:55.120 INFO  Chat: Ann says \"my secret\"\n", names) == "21:03:55.120 INFO  Chat: (a line, not kept)\n");
    CHECK(ScrubLine("21:03:55.120 INFO  Chat: we say \"it's \"quoted\"\"\n", names).find("quoted") == std::string::npos);
    CHECK(ScrubLine("21:03:55.120 INFO  Chat: typing goes through the game's window", names).find("typing") != std::string::npos);
    CHECK(ScrubLine("Ann hit Annie, Big Hal's dog", names) == "player 1 hit Annie, host's dog");
    CHECK(ScrubLine("Player at X", names) == "Player at X");
    CHECK(ScrubLine("from 192.168.1.20:27960 to 10.0.0.1, 0.1.13, 12.5", {}) == "from (address) to (address), 0.1.13, 12.5");
    CHECK(ScrubLine("steam:76561198000000001 at 76561198", {}) == "steam:(address) at 76561198");
    CHECK(ScrubLine("saved C:\\Users\\someone\\Documents\\x.fos", {}) == "saved C:\\Users\\(user)\\Documents\\x.fos");
}

TEST(mark_files_hold_the_right_minutes)
{
    CHECK(coop::LogLineTime("21:03:55.120 INFO  x") == ((21 * 60 + 3) * 60 + 55) * 1000 + 120);
    CHECK(coop::LogLineTime("Stack: 21:03") == -1 && coop::LogLineTime("") == -1);
    constexpr int64_t kDay = 24 * 3600 * 1000;
    CHECK(coop::InSpan(500, kDay - 1000, 1000) && coop::InSpan(kDay - 500, kDay - 1000, 1000) && !coop::InSpan(2000, kDay - 1000, 1000));

    std::filesystem::path dir = std::filesystem::temp_directory_path() / "nvcoop-mark-test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    coop::MarkInfo info;
    info.id = 0xA1B2C3D4;
    info.number = 3;
    info.by = "player 1";
    info.role = "host";
    info.at = coop::WallMs();
    info.from = info.at - coop::kMarkKeepBeforeMs;
    info.to = info.at + 1000;
    info.presses = {{"player 1", info.at}};
    info.clockKnown = true;
    info.clockOffsetMs = -52800;
    info.names = {{"Ann", "player 1"}};
    auto stamp = [](uint64_t wall) {
        FILETIME f;
        ULARGE_INTEGER t;
        t.QuadPart = wall * 10000 + 116444736000000000ull;
        f = {t.LowPart, t.HighPart};
        SYSTEMTIME s, l;
        FileTimeToSystemTime(&f, &s);
        SystemTimeToTzSpecificLocalTime(nullptr, &s, &l);
        char text[32];
        std::snprintf(text, sizeof(text), "%02d:%02d:%02d.%03d INFO  ", l.wHour, l.wMinute, l.wSecond, l.wMilliseconds);
        return std::string(text);
    };
    std::string log = (dir / "NVCoop.log").string();
    std::FILE* f = _fsopen(log.c_str(), "wb", _SH_DENYNO);
    std::fputs((stamp(info.from - 5000) + "too old\n").c_str(), f);
    std::fputs((stamp(info.from + 5000) + "Ann did it\nand a second row\n").c_str(), f);
    std::fputs((stamp(info.to + 5000) + "too new\n").c_str(), f);
    std::fclose(f);

    std::string root = (dir / "marks").string(), why;
    CHECK(coop::LastMarkNumber(root) == 0);
    std::string folder = coop::WriteMark(root, info, log, why);
    CHECK(!folder.empty() && why.empty() && folder.find("-mark-003-a1b2c3d4") != std::string::npos);
    CHECK(coop::LastMarkNumber(root) == 3);
    auto read = [](const std::string& path) {
        std::string text(4096, 0);
        std::FILE* in = _fsopen(path.c_str(), "rb", _SH_DENYNO);
        text.resize(in ? std::fread(text.data(), 1, text.size(), in) : 0);
        if (in)
            std::fclose(in);
        return text;
    };
    std::string kept = read(folder + "\\log.txt"), json = read(folder + "\\mark.json");
    CHECK(kept.find("player 1 did it\nand a second row\n") != std::string::npos && kept.find("too") == std::string::npos);
    CHECK(json.find("\"id\": \"a1b2c3d4\"") != std::string::npos && json.find("\"add_for_host_ms\": -52800") != std::string::npos &&
        json.find("Ann") == std::string::npos);
    CHECK(coop::AddMarkNote(folder, "player 1", "twice") && read(folder + "\\notes.txt") == "player 1: twice\r\n");
    CHECK(coop::WriteMark(root, info, (dir / "none.log").string(), why).empty() && !why.empty());
    std::filesystem::remove_all(dir);
}

TEST(marks_the_game_made_are_thinned_out_and_a_players_stay)
{
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "nvcoop-prune-test";
    std::filesystem::remove_all(dir);
    auto make = [&](const std::string& name) {
        std::filesystem::create_directories(dir / name);
        std::ofstream(dir / name / "mark.json") << "{}";
    };
    make("20261222-010000-mark-001-00000001");
    make("20261222-010100-sync-000-00000002");
    make("20261222-010200-freeze-000-00000003");
    make("20261222-010300-crash-000-00000004");
    make("20261222-010400-crash-002-00000005");   // a player's mark that a crash cut short
    CHECK(coop::PruneAutoMarks(dir.string(), 3) == 0 && coop::PruneAutoMarks(dir.string(), 1) == 2);
    CHECK(std::filesystem::exists(dir / "20261222-010000-mark-001-00000001") &&
        !std::filesystem::exists(dir / "20261222-010100-sync-000-00000002") &&
        !std::filesystem::exists(dir / "20261222-010200-freeze-000-00000003") &&
        std::filesystem::exists(dir / "20261222-010300-crash-000-00000004") &&
        std::filesystem::exists(dir / "20261222-010400-crash-002-00000005"));
    std::filesystem::remove_all(dir);
}

TEST(recorder_rows_are_json_and_keep_only_the_last_minutes)
{
    rec::Fields f;
    f.Id("ref", 0x10A2B3).Text("name", "Doc \"M\"").Real("hp", 12.34).Num("n", -5).Yes("dead", true).Real("bad", NAN);
    CHECK(rec::RowText(1000, "npc", f) ==
        "{\"t\":1000,\"k\":\"npc\",\"ref\":\"0010A2B3\",\"name\":\"Doc \\\"M\\\"\",\"hp\":12.3,\"n\":-5,\"dead\":1,\"bad\":null}\n");
    CHECK(rec::RowText(1000, "x", {}) == "{\"t\":1000,\"k\":\"x\"}\n");
    CHECK(rec::RowTime("{\"t\":1000,\"k\":\"x\"}") == 1000 && rec::RowTime("junk") == -1);

    std::filesystem::path dir = std::filesystem::temp_directory_path() / "nvcoop-rows-test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string rows = dir.string();
    auto piece = [&](uint64_t start, const std::string& text) {
        char name[48];
        std::snprintf(name, sizeof(name), "rows-%013llu.jsonl", static_cast<unsigned long long>(start));
        std::ofstream(dir / name, std::ios::binary) << text;
    };
    const uint64_t t = 1766380000000;
    piece(t, rec::RowText(t + 1, "old", {}));
    piece(t + 15000, rec::RowText(t + 15001, "a", {}) + rec::RowText(t + 20000, "b", rec::Fields().Text("who", "Ann")));
    piece(t + 30000, rec::RowText(t + 30001, "c", {}) + "{\"t\":" + std::to_string(t + 30002) + ",\"k\":\"cut");
    CHECK(rec::PiecesIn(rows).size() == 3);
    coop::MarkInfo info;
    info.from = t + 15000;
    info.to = t + 30002;
    info.names = {{"Ann", "player 1"}};
    std::string out = (dir / "out.jsonl").string();
    CHECK(rec::CopyRows(rows, out, info));
    std::ifstream in(out, std::ios::binary);
    std::string kept((std::istreambuf_iterator<char>(in)), {});
    in.close();
    CHECK(kept.find("\"old\"") == std::string::npos && kept.find("cut") == std::string::npos && kept.find("Ann") == std::string::npos);
    CHECK(kept.find("\"a\"") != std::string::npos && kept.find("player 1") != std::string::npos && kept.find("\"c\"") != std::string::npos);
    rec::RemoveOld(rows, t + 15000 + rec::kKeepMs);
    CHECK(rec::PiecesIn(rows).size() == 3);
    rec::RemoveOld(rows, t + 15001 + rec::kKeepMs);
    CHECK(rec::PiecesIn(rows).size() == 2);
    rec::RemoveOld(rows, t * 2);   // never the one being written
    CHECK(rec::PiecesIn(rows).size() == 1);
    std::filesystem::remove_all(dir);
}

TEST(recorder_writes_from_many_threads_and_while_crashing)
{
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "nvcoop-rows-live";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string rows = dir.string();
    auto count = [&] {
        size_t n = 0;
        for (const std::string& p : rec::PiecesIn(rows))
        {
            std::ifstream in(p, std::ios::binary);
            for (std::string line; std::getline(in, line);)
                n += rec::RowTime(line.c_str()) > 0 && line.back() == '}';
        }
        return n;
    };
    rec::Row("early", {});   // not open: nothing, and no harm
    CHECK(rec::Open(rows));
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([i] {
            for (int n = 0; n < 200; ++n)
                rec::Row("n", rec::Fields().Num("i", i).Num("n", n));
        });
    for (auto& t : threads)
        t.join();
    rec::Flush();
    CHECK(count() + rec::Dropped() == 800 && rec::Dropped() == 0);
    std::string big(60 * 1024, 'x');
    for (int i = 0; i < 8; ++i)   // more than the buffer takes at once: some are dropped, and counted
        rec::Row("big", rec::Fields().Text("x", big));
    rec::Close();
    CHECK(count() + rec::Dropped() == 808 && count() > 800);
    rec::Row("late", {});
    CHECK(count() + rec::Dropped() == 808);
    std::filesystem::remove_all(dir);
}

TEST(recorder_leftovers_of_a_crash_become_a_mark)
{
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "nvcoop-rows-left";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string rows = dir.string(), log = (dir / "NVCoop.previous.log").string(), state = rows + "\\state.txt";
    coop::MarkInfo now, got;
    now.role = "player 1";
    now.clockKnown = true;
    now.clockOffsetMs = -52800;
    now.clockTripMs = 12;
    now.version = "Courier Party 1.0";
    now.protocol = 91;
    now.names = {{"Big Hal", "host"}, {"Ann", "player 1"}};
    CHECK(!rec::TakeLeftover(rows, log, got));
    const uint64_t t = 1766380000000;
    std::ofstream(dir / "rows-1766380000000.jsonl", std::ios::binary) << rec::RowText(t + 200000, "npc", {}) << "{\"t\":17";
    CHECK(!rec::TakeLeftover(rows, log, got));   // closed properly: no state
    CHECK(rec::SaveState(state, now) && rec::SaveState(state, now));
    std::ofstream(log, std::ios::binary) << "21:03:55.120 INFO  fine\n21:03:55.121 ERROR CRASH: access violation\n";
    CHECK(rec::TakeLeftover(rows, log, got));
    CHECK(got.reason == "crash" && got.ended == "crash" && got.by == "player 1" && got.at == t + 200000 && got.from == t + 20000 && got.to >= got.at);
    CHECK(got.clockKnown && got.clockOffsetMs == -52800 && got.clockTripMs == 12 && got.names == now.names && got.protocol == 91 &&
        got.version == now.version && got.alone);

    now.id = 0xABCD;   // one was running: it keeps its number and start
    now.number = 4;
    now.by = "host";
    now.at = t + 195000;
    now.from = t + 15000;
    now.to = t + 215000;
    now.presses = {{"host", now.at}};
    std::ofstream(log, std::ios::binary) << "21:03:55.120 INFO  fine\n";
    CHECK(rec::SaveState(state, now) && rec::TakeLeftover(rows, log, got));
    CHECK(got.reason == "mark" && got.ended == "stopped" && got.id == 0xABCD && got.number == 4 && got.from == now.from &&
        got.at == now.at && got.to == t + 202000 && got.presses == now.presses && !got.alone);
    now.alone = true;   // and one pressed with nobody else there stays this PC's
    CHECK(rec::SaveState(state, now) && rec::TakeLeftover(rows, log, got) && got.alone);
    std::ofstream(state, std::ios::binary) << "mark 1\nid 5\n";   // cut short
    CHECK(!rec::TakeLeftover(rows, log, got));
    rec::ClearLeftover(rows);
    CHECK(rec::PiecesIn(rows).empty() && !std::filesystem::exists(state));
    std::filesystem::remove_all(dir);
}

// The feed line that crashed the game at FalloutNV.exe+6AA60A: 304 bytes with nothing for the game's squeeze to drop,
// so the game's closing zero went one byte past its 304-byte buffer.
static std::string FeedLineXml(int slot)
{
    return "<image name=\"NVCoopFeedLine" + std::to_string(slot) + "\"><visible>0</visible>"
        "<filename>interface\\shared\\line\\glow_tip_line_horizontal.dds</filename>"
        "<x>0</x><y>0</y><depth>4</depth><width>616</width><height>8</height><zoom>-1</zoom><alpha>0</alpha>"
        "<brightness>-1</brightness><red>255</red><green>255</green><blue>255</blue></image>";
}

TEST(health_bar_follows_a_players_health)
{
    CHECK(!coop::HealthBarFor(0, 0).show);      // not heard yet
    CHECK(!coop::HealthBarFor(0, 200).show);    // down
    CHECK(!coop::HealthBarFor(-5, 200).show);
    CHECK((coop::HealthBarFor(200, 200) == coop::HealthBar{true, 100, false}));
    CHECK((coop::HealthBarFor(250, 200) == coop::HealthBar{true, 100, false}));   // over the maximum
    CHECK((coop::HealthBarFor(100, 200) == coop::HealthBar{true, 50, false}));
    CHECK((coop::HealthBarFor(50, 200) == coop::HealthBar{true, 25, false}));
    CHECK((coop::HealthBarFor(48, 200) == coop::HealthBar{true, 24, true}));
    CHECK((coop::HealthBarFor(0.1f, 200) == coop::HealthBar{true, 1, true}));     // alive always shows something
}

TEST(ui_xml_squeeze_matches_the_game)
{
    CHECK(coop::SqueezedXmlLength("<a>\n\t<b/>\r\n</a>") == 11);
    CHECK(coop::SqueezedXmlLength("<a>  <b />  </a>") == 11);
    CHECK(coop::SqueezedXmlLength("<a><!-- note --><b/></a>") == 11);
    CHECK(coop::SqueezedXmlLength("<text> x  y </text>") == 16);
    // The crash: nothing to drop, so the zero goes at index 304 of a 304-byte buffer.
    const std::string line = FeedLineXml(12);
    CHECK(line.size() == 304);
    CHECK(coop::SqueezedXmlLength(line) == line.size());
}

TEST(ui_xml_leaves_room_for_the_games_zero)
{
    for (int slot = 0; slot < 14; ++slot)
    {
        const std::string safe = coop::SafeUiXml(FeedLineXml(slot));
        CHECK(coop::SqueezedXmlLength(safe) < safe.size());
        CHECK(safe.size() % 4 != 0);
    }
    for (size_t n = 1; n < 64; ++n)
    {
        const std::string text = "<a>" + std::string(n, 'x') + "</a>";
        const std::string safe = coop::SafeUiXml(text);
        CHECK(coop::SqueezedXmlLength(safe) < safe.size());
        CHECK(safe.size() % 4 != 0);
        CHECK(coop::SqueezedXmlLength(safe) == coop::SqueezedXmlLength(text));
    }
}

TEST(video_pieces_say_when_they_are)
{
    coop::VideoPiece p{1766380000000ull, 10021}, back;
    CHECK(coop::VideoPieceName(p) == "1766380000000-10021.mp4");
    CHECK(coop::ParseVideoPiece(coop::VideoPieceName(p), back) && back.start == p.start && back.length == p.length);
    for (const char* bad : {"1766380000000.part", "1766380000000-.mp4", "1766380000000-12x.mp4", "x766380000000-1.mp4",
             "1766380000000-10021.mp4.mp4", "", "-1.mp4", "1766380000000-1234567890.mp4"})
        CHECK(!coop::ParseVideoPiece(bad, back));
    CHECK(coop::Overlaps(p, p.start + 10021, p.start + 20000) && !coop::Overlaps(p, p.start + 10022, p.start + 20000));
    CHECK(coop::Overlaps(p, 0, p.start) && !coop::Overlaps(p, 0, p.start - 1));
}

TEST(video_keeps_the_windows_shape)
{
    auto is = [](coop::VideoSize s, uint32_t w, uint32_t h) { return s.width == w && s.height == h; };
    CHECK(is(coop::FitVideo(2560, 1440), 1280, 720) && is(coop::FitVideo(1920, 1200), 1152, 720));
    CHECK(is(coop::FitVideo(634, 331), 634, 332) || is(coop::FitVideo(634, 331), 634, 330));
    CHECK(is(coop::FitVideo(3440, 1440), 1280, 536) && is(coop::FitVideo(0, 100), 0, 0));
}

TEST(video_goes_with_its_mark)
{
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "nvcoop-video-test", pieces = dir / "pieces", mark = dir / "marks" / "m1",
        later = dir / "marks" / "m2";
    fs::remove_all(dir);
    for (const fs::path& d : {pieces, mark, later})
        fs::create_directories(d);
    const uint64_t t = 1766380000000ull;
    auto file = [&](uint64_t start) { return coop::VideoPieceName({start, 10000}); };
    for (uint64_t start : {t, t + 10000, t + 20000, t + 30000})
        std::ofstream(pieces / file(start)) << "12345";
    std::ofstream(pieces / "1766380040000.part") << "not whole";
    size_t kept = 0;
    CHECK(coop::KeepVideo(pieces.string(), mark.string(), t + 12000, t + 25000, kept) && kept == 2);
    CHECK(coop::KeepVideo(pieces.string(), mark.string(), t + 12000, t + 32000, kept) && kept == 3);   // the late one too
    CHECK(coop::KeptVideoBytes((dir / "marks").string()) == 15);
    CHECK(coop::PruneVideoPieces(pieces.string(), t + 30000) == 2);
    CHECK(coop::PruneVideoPieces(pieces.string(), ~0ull) == 2 && fs::exists(pieces / "1766380040000.part"));
    CHECK(fs::exists(mark / "video" / file(t + 10000)));   // the mark's stay
    coop::MoveVideo(mark.string(), later.string());
    CHECK(!fs::exists(mark / "video" / file(t + 10000)) && fs::exists(later / "video" / file(t + 10000)));
    std::ofstream(later / "video" / "mine.txt") << "someone's own";
    coop::RemoveVideo(later.string());
    CHECK(coop::KeptVideoBytes((dir / "marks").string()) == 0 && fs::exists(later / "video" / "mine.txt"));
    fs::remove_all(dir);
}

TEST(a_treatment_is_the_last_speakers)
{
    constexpr uint8_t kHost = coop::DoctorPatients::kHost;
    coop::DoctorPatients p;
    CHECK(p.PatientOf(0x115C5F) == kHost);
    p.Said(0x115C5F, 0x124B09, 2);
    CHECK(p.PatientOf(0x115C5F) == 2 && p.PatientOf(0x124B09) == 2);   // by the doctor and by the doctor's script
    CHECK(p.PatientOf(0xED4DD) == kHost);
    p.Said(0x115C5F, 0x124B09, 1);
    CHECK(p.PatientOf(0x124B09) == 1);
    p.Said(0x115C5F, 0x124B09, kHost);   // our own line there: our treatment
    CHECK(p.PatientOf(0x115C5F) == kHost && p.PatientOf(0x124B09) == kHost);
    p.Said(0xED4DD, 0, 3);   // no script: nothing kept under 0
    CHECK(p.PatientOf(0) == kHost);
    p.Clear();
    CHECK(p.PatientOf(0xED4DD) == kHost);
    CHECK(coop::IsCureQuest(coop::kDoctorsQuest) && !coop::IsCureQuest(coop::kClinicTimerQuest));
    CHECK(coop::CurableValue(16) && coop::CurableValue(54) && !coop::CurableValue(5) && !coop::CurableValue(-1));
}

TEST(a_bodyguard_is_hired_and_sent_off_by_its_lines)
{
    for (const coop::Bodyguard& g : coop::kBodyguards)
    {
        CHECK(coop::GuardLineOf(g.hireLine).ref == g.ref && coop::GuardLineOf(g.hireLine).hired);
        CHECK(coop::GuardLineOf(g.sendOffLine).ref == g.ref && !coop::GuardLineOf(g.sendOffLine).hired);
    }
    CHECK(coop::GuardLineOf(0).ref == 0 && coop::GuardLineOf(0x00115C2C).ref == 0);   // Orris has a quest of his own
    // Freeside's three worlds and any building; not the Mojave
    CHECK(coop::GuardStays(0x0012D94D, false) && coop::GuardStays(0x0010BEEA, false) && coop::GuardStays(0x0012D94E, false));
    CHECK(coop::GuardStays(0x0001234, true) && !coop::GuardStays(0x000DA726, false));
}

TEST(implants_are_counted_from_the_perks)
{
    std::array<bool, coop::kImplants.size()> has{};
    CHECK(coop::CountImplants(has, 5).count == 0 && !coop::CountImplants(has, 5).full);
    has[0] = has[7] = true;
    CHECK(coop::CountImplants(has, 3).count == 2 && !coop::CountImplants(has, 3).full);
    CHECK(coop::CountImplants(has, 2).full && coop::CountImplants(has, 1).full);
    // the clinic's own variables only: its donation and what the doctor mentioned stay shared
    CHECK(coop::IsOwnImplantVar(coop::kClinicQuest, 2) && coop::IsOwnImplantVar(coop::kClinicQuest, 13));
    CHECK(!coop::IsOwnImplantVar(coop::kClinicQuest, 1) && !coop::IsOwnImplantVar(coop::kClinicQuest, 9) &&
        !coop::IsOwnImplantVar(coop::kClinicQuest, 10));
    CHECK(!coop::IsOwnImplantVar(coop::kDoctorsQuest, 2));
}

TEST(a_friends_murder_is_theirs_once_and_not_for_ever)
{
    coop::FriendMurders m;
    const uint32_t start = 0xFFFFFF00;   // the clock may turn over
    m.Note(0x10, 0xFF000001, start);
    m.Note(0x20, 0xFF000002, start + 5);
    CHECK(m.Take(0x30, start + 10) == 0);
    CHECK(m.Take(0x10, start + 3000) == 0xFF000001);
    CHECK(m.Take(0x10, start + 3001) == 0);   // once
    CHECK(m.Take(0x20, start + 5 + coop::FriendMurders::kKeepMs + 1) == 0);
    m.Note(0x20, 0xFF000002, start);
    m.Forget(0x20);   // the host killed it after all
    CHECK(m.Take(0x20, start + 1) == 0);
    for (uint32_t i = 1; i <= coop::FriendMurders::kMost + 5; ++i)
        m.Note(i, 0xFF000001, start);
    CHECK(m.Take(coop::FriendMurders::kMost, start) != 0);
    CHECK(m.Take(coop::FriendMurders::kMost + 1, start) == 0);
    m.Note(500, 0xFF000001, start + coop::FriendMurders::kKeepMs + 1);   // the old ones have made room
    CHECK(m.Take(500, start + coop::FriendMurders::kKeepMs + 2) == 0xFF000001);
}

TEST(call_scan_finds_the_one_call)
{
    // at 0x1000: push; call 0x2000; nop; call 0x3000; ret
    const uint8_t code[] = {0x50, 0xE8, 0xFA, 0x0F, 0x00, 0x00, 0x90, 0xE8, 0xF4, 0x1F, 0x00, 0x00, 0xC3};
    CHECK(coop::FindOnlyCall(code, sizeof(code), 0x1000, 0x2000) == 1);
    CHECK(coop::FindOnlyCall(code, sizeof(code), 0x1000, 0x3000) == 7);
    CHECK(coop::FindOnlyCall(code, sizeof(code), 0x1000, 0x4000) == -1);
    // the same code moved: no call reaches 0x2000 any more
    CHECK(coop::FindOnlyCall(code, sizeof(code), 0x1100, 0x2000) == -1);
    // a call cut off at the end isn't read past it
    CHECK(coop::FindOnlyCall(code, 5, 0x1000, 0x2000) == -1);
}

TEST(call_scan_refuses_two_calls)
{
    // call 0x2000 twice: not what we expect, so nothing is patched
    const uint8_t code[] = {0xE8, 0xFB, 0x0F, 0x00, 0x00, 0xE8, 0xF6, 0x0F, 0x00, 0x00};
    CHECK(coop::FindOnlyCall(code, sizeof(code), 0x1000, 0x2000) == -1);
}

TEST(a_rerolled_original_that_comes_back_on_is_switched_off_again_then_made_harmless)
{
    using coop::KeepOff;
    const uint32_t raider = 0x6041610;
    coop::KeptOff k;
    CHECK(k.Look(raider, 1000, false) == KeepOff::Nothing);
    CHECK(k.Look(raider, 1000, true) == KeepOff::Nothing);
    CHECK(k.Look(raider, 1000 + coop::kKeepOffRetryMs - 1, true) == KeepOff::Nothing);
    CHECK(k.Look(raider, 1000 + coop::kKeepOffRetryMs, true) == KeepOff::SwitchOff);
    CHECK(k.Look(raider, 1000 + coop::kKeepOffRetryMs + 10, true) == KeepOff::Nothing);
    CHECK(k.Look(raider, 1000 + 2 * coop::kKeepOffRetryMs, true) == KeepOff::SwitchOff);
    CHECK(!k.IsFrozen(raider));
    CHECK(k.Look(raider, 1000 + coop::kKeepOffFreezeMs, true) == KeepOff::Freeze);
    CHECK(k.IsFrozen(raider) && k.FrozenCount() == 1);
    CHECK(k.Look(raider, 1000 + coop::kKeepOffFreezeMs + 5000, true) == KeepOff::Nothing);
    k.NoteGhost(raider, true);
    coop::KeptOff::Gone gone = k.Forget(raider);
    CHECK(gone.frozen && gone.wasGhost);
    CHECK(!k.IsFrozen(raider) && k.FrozenCount() == 0);
    CHECK(!k.Forget(raider).frozen);
}

TEST(a_rerolled_original_that_stays_off_is_left_alone)
{
    using coop::KeepOff;
    const uint32_t trooper = 0x14633D;
    coop::KeptOff k;
    CHECK(k.Look(trooper, 1000, true) == KeepOff::Nothing);
    CHECK(k.Look(trooper, 1200, false) == KeepOff::Nothing);
    for (uint32_t t = 1500; t < 20000; t += 500)
        CHECK(k.Look(trooper, t, false) == KeepOff::Nothing);
    CHECK(k.Look(trooper, 20000, true) == KeepOff::Nothing);
    CHECK(k.Look(trooper, 20000 + coop::kKeepOffRetryMs, true) == KeepOff::SwitchOff);
    CHECK(k.Look(trooper, 20000 + coop::kKeepOffRetryMs + 100, false) == KeepOff::Nothing);
    CHECK(k.Look(trooper, 30000, true) == KeepOff::Nothing);
    CHECK(!k.IsFrozen(trooper));
    k.Clear();
    CHECK(k.FrozenCount() == 0 && !k.Forget(trooper).frozen);
}

TEST(an_original_comes_back_on_only_with_its_enable_parent)
{
    CHECK(coop::RestoreOn(false, false, false));
    CHECK(coop::RestoreOn(false, true, false));
    CHECK(coop::RestoreOn(true, true, false));
    CHECK(!coop::RestoreOn(true, false, false));
    CHECK(coop::RestoreOn(true, false, true));   // the opposite of its parent
    CHECK(!coop::RestoreOn(true, true, true));
}

TEST(our_npc_made_while_playing_is_never_the_hosts_same_numbered_one)
{
    const uint32_t wastelander = 0xFF002DA0, settler = 0x104F0A;
    coop::HostSide s = coop::WhoRuns(wastelander, true, true, false);
    CHECK(!s.shared && !s.ourCopy);
    s = coop::WhoRuns(wastelander, true, false, true);
    CHECK(!s.shared && s.ourCopy);
    s = coop::WhoRuns(wastelander, false, false, false);
    CHECK(!s.shared && !s.ourCopy);

    s = coop::WhoRuns(settler, true, false, false);
    CHECK(s.shared && !s.ourCopy);
    s = coop::WhoRuns(settler, true, true, false);
    CHECK(s.shared && s.ourCopy);
    s = coop::WhoRuns(settler, false, false, false);
    CHECK(!s.shared && !s.ourCopy);

    coop::LocalActor own;
    own.ref = wastelander;
    s = coop::WhoRuns(own.ref, true, true, false);
    own.ourCopy = s.ourCopy;
    own.sharedByHost = s.shared;
    CHECK(coop::ShouldHold(own, false));
}

namespace
{
    // the game's relations between the factions the tests use: everyone the party is at war with hates PlayerFaction
    int TestPair(int soFar, uint32_t a, uint32_t b)
    {
        constexpr uint32_t kPlayers = coop::kDisguisePlayerFaction, kNcr = coop::kDisguiseNcrFaction;
        auto is = [&](uint32_t x, uint32_t y) { return (a == x && b == y) || (a == y && b == x); };
        int pair = coop::kReactNeutral;
        if (is(kPlayers, kNcr) || is(0x00134B49, kNcr) || is(0x00134B4A, kNcr) || is(0x00134B47, 0x0001D3FE))
            pair = coop::kReactEnemy;
        if (is(kPlayers, 0x00134B6C))
            pair = coop::kReactAlly;   // our player wears NCR armour
        return coop::FoldReaction(soFar, pair);
    }

    int TestReaction(std::initializer_list<uint32_t> npc, uint32_t disguise, bool seenThrough = false)
    {
        int reaction = coop::kReactNeutral;
        for (uint32_t f : npc)
            reaction = coop::DisguisedPair(reaction, f, coop::kDisguisePlayerFaction, disguise, seenThrough, TestPair);
        return reaction;
    }
}

TEST(disguise_is_what_the_friend_wears)
{
    auto script = [](uint32_t item) -> uint32_t { return item == 1 ? 0x0012B03C : item == 2 ? 0x001264EB :
        item >= 0x00100000 ? 0x00163116 : 0; };
    using Worn = std::vector<uint32_t>;
    CHECK(coop::DisguiseOf(Worn{}, script) == 0);
    CHECK(coop::DisguiseOf(Worn{5, 1}, script) == coop::kDisguiseNcr);
    CHECK(coop::DisguiseOf(Worn{2}, script) == coop::kDisguiseLegion);
    CHECK(coop::DisguiseOf(Worn{coop::kWhiteGloveMask}, script) == 0);
    CHECK(coop::DisguiseOf(Worn{coop::kWhiteGloveFormal}, script) == 0);
    CHECK(coop::DisguiseOf(Worn{coop::kWhiteGloveFormal, coop::kWhiteGloveMask}, script) == coop::kDisguiseWhiteGlove);
}

TEST(disguise_covers_only_who_wears_it)
{
    constexpr uint32_t kNcr = coop::kDisguiseNcrFaction, kFooled = 0x00134B6C;
    // at war with the NCR, and our own player is in NCR armour: that mustn't cover a friend without it
    CHECK(TestReaction({kNcr, kFooled}, 0) == coop::kReactEnemy);
    CHECK(TestReaction({kFooled, kNcr}, 0) == coop::kReactEnemy);
    CHECK(TestReaction({kNcr, kFooled}, coop::kDisguiseNcr) == coop::kReactAlly);
    CHECK(TestReaction({kFooled, kNcr}, coop::kDisguiseNcr) == coop::kReactAlly);
    // someone of the NCR who isn't fooled by it
    CHECK(TestReaction({kNcr}, coop::kDisguiseNcr) == coop::kReactEnemy);
    // Legion armour makes the NCR an enemy; nobody else
    CHECK(TestReaction({kNcr, kFooled}, coop::kDisguiseLegion) == coop::kReactEnemy);
    CHECK(TestReaction({0x00001234}, coop::kDisguiseLegion) == coop::kReactNeutral);
    // the pair the other way round is the same
    CHECK(coop::DisguisedPair(0, coop::kDisguisePlayerFaction, kFooled, coop::kDisguiseNcr, false, TestPair) ==
        coop::kReactAlly);
    CHECK(coop::DisguisedPair(0, coop::kDisguisePlayerFaction, kFooled, 0, false, TestPair) == coop::kReactNeutral);
    // pairs without the player's faction are the game's
    CHECK(coop::DisguisedPair(0, kNcr, 0x00134B49, 0, false, TestPair) == coop::kReactEnemy);
}

TEST(officers_and_dogs_see_through_a_disguise)
{
    constexpr uint32_t kNcr = coop::kDisguiseNcrFaction, kFooled = 0x00134B6C, kRangers = 0x0012676F;
    CHECK(coop::SeesThroughDisguises(kRangers) && coop::SeesThroughDisguises(0x001252C7));
    CHECK(!coop::SeesThroughDisguises(kNcr) && !coop::SeesThroughDisguises(kFooled) && !coop::SeesThroughDisguises(0));
    // a ranger, before and after the friend came close
    CHECK(TestReaction({kNcr, kFooled, kRangers}, coop::kDisguiseNcr) == coop::kReactAlly);
    CHECK(TestReaction({kNcr, kFooled, kRangers}, coop::kDisguiseNcr, true) == coop::kReactEnemy);
    // the armour still makes its enemies hate the wearer
    CHECK(TestReaction({0x0001D3FE}, coop::kDisguiseNcr, true) == coop::kReactEnemy);
}

TEST(disguise_follows_the_truces)
{
    using namespace coop;
    CHECK(WithTruces(kDisguiseNcr, false, false) == kDisguiseNcr);
    CHECK(WithTruces(kDisguiseNcr, true, false) == (kDisguiseNcr | kDisguiseBrotherhood));
    CHECK(WithTruces(kDisguiseNcr, true, true) == (kDisguiseNcr | kDisguiseBrotherhood | kDisguiseKhans));
    CHECK(WithTruces(kDisguiseKhans, true, true) == (kDisguiseNcr | kDisguiseKhans));
    CHECK(WithTruces(kDisguiseLegion, true, true) == kDisguiseLegion);
    CHECK(WithTruces(0, true, true) == 0);
    // Brotherhood armour with a truce: an NCR soldier the disguise doesn't fool isn't an enemy for it any more
    CHECK(TestReaction({0x0001D3FE}, kDisguiseNcr) == kReactEnemy);
    CHECK(TestReaction({0x0001D3FE}, kDisguiseNcr | kDisguiseBrotherhood) == kReactAlly);
}

TEST(reactions_fold_as_the_games_do)
{
    using namespace coop;
    CHECK(FoldReaction(kReactNeutral, kReactEnemy) == kReactEnemy);
    CHECK(FoldReaction(kReactEnemy, kReactNeutral) == kReactEnemy);
    CHECK(FoldReaction(kReactEnemy, kReactFriend) == kReactFriend);
    CHECK(FoldReaction(kReactFriend, kReactEnemy) == kReactFriend);
    CHECK(FoldReaction(kReactFriend, kReactAlly) == kReactAlly);
    CHECK(FoldReaction(kReactAlly, kReactEnemy) == kReactAlly);
}

namespace
{
    using TestFn = int(__cdecl*)(int);
    TestFn g_testOriginal = nullptr;
    std::atomic<int> g_testNoOriginal{0};

    int __cdecl TestHook(int x)
    {
        TestFn original = g_testOriginal;
        if (!original)
            return ++g_testNoOriginal, x;
        return original(x) + 1000;
    }

    // Other threads call `code` all the time while `hook` changes it: each call must be the old one or the whole new one
    int WrongWhileHooked(uint8_t* code, const std::function<bool()>& hook)
    {
        g_testOriginal = nullptr;
        std::atomic<bool> stop{false};
        std::atomic<int> running{0}, wrong{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 3; ++i)
            threads.emplace_back([&] {
                ++running;
                while (!stop)
                {
                    int got = reinterpret_cast<TestFn>(code)(7);
                    wrong += got != 7 && got != 1007;
                }
            });
        while (running < 3)
            std::this_thread::yield();
        wrong += !hook();
        wrong += reinterpret_cast<TestFn>(code)(7) != 1007;
        stop = true;
        for (std::thread& t : threads)
            t.join();
        return wrong;
    }
}

namespace
{
    // nop; again: cmp [ecx], dl; je again; ret. A thread waits between the first instructions until [ecx] changes
    const uint8_t kWaits[] = {0x90, 0x38, 0x11, 0x74, 0xFC, 0xC3, 0x90, 0x90, 0x90};
    using WaitsFn = void(__fastcall*)(volatile char* go, int zero);
    std::atomic<int> g_waitsHooked{0};
    void __fastcall WaitsHook(volatile char*, int) { ++g_waitsHooked; }

    struct WaitsPage
    {
        uint8_t* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        volatile char go = 0;
        WaitsFn original = nullptr;
        std::atomic<bool> in{false};
        std::thread inside;

        WaitsPage()
        {
            std::memcpy(code, kWaits, sizeof(kWaits));
            inside = std::thread([this] {
                in = true;
                reinterpret_cast<WaitsFn>(code)(&go, 0);
            });
            while (!in)
                std::this_thread::yield();
            Sleep(20);
        }
        ~WaitsPage()
        {
            go = 1;
            if (inside.joinable())
                inside.join();
            VirtualFree(code, 0, MEM_RELEASE);
        }
        bool Hook()
        {
            return game::HookStart(reinterpret_cast<uintptr_t>(code), kWaits, 5,
                reinterpret_cast<const void*>(&WaitsHook), original);
        }
    };
}

TEST(a_hook_waits_for_a_thread_that_stands_where_its_jump_goes)
{
    // The hook gives up after a second, and each of its tries stops this thread too: on a busy PC the 150 ms can last
    // longer than that, and then this try says nothing.
    for (int tries = 0; tries < 20; ++tries)
    {
        g_waitsHooked = 0;
        WaitsPage p;
        std::atomic<int> result{-1};
        const DWORD began = GetTickCount();
        std::thread hooking([&] { result = p.Hook(); });
        Sleep(150);
        const int then = result;
        const DWORD took = GetTickCount() - began;
        if (took > 700)
        {
            std::printf("  a try took %lu ms, hook said %d: again\n", took, then);
            hooking.join();
            continue;
        }
        CHECK(then == -1);
        CHECK(std::memcmp(p.code, kWaits, sizeof(kWaits)) == 0);   // nothing written under it
        p.go = 1;
        hooking.join();
        p.inside.join();
        CHECK(result == 1);
        CHECK(g_waitsHooked == 0);   // it went on in the old code
        reinterpret_cast<WaitsFn>(p.code)(&p.go, 0);
        CHECK(g_waitsHooked == 1);
        p.original(&p.go, 0);
        CHECK(g_waitsHooked == 1);
        return;
    }
    CHECK(false);   // never quick enough to tell
}

TEST(a_hook_gives_up_on_a_thread_that_stays_where_its_jump_goes)
{
    WaitsPage p;
    CHECK(!p.Hook());
    CHECK(std::memcmp(p.code, kWaits, sizeof(kWaits)) == 0);
}

TEST(a_hook_holds_threads_that_allocate_start_others_and_hook_themselves)
{
    static const uint8_t kFunction[] = {0xB8, 0, 0, 0, 0, 0x03, 0x44, 0x24, 0x04, 0xC3};
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; ++i)
        threads.emplace_back([&] {
            while (!stop)
                delete[] new char[100 + rand() % 5000];
        });
    threads.emplace_back([&] {
        while (!stop)
            std::thread([] { LoadLibraryA("version.dll"); }).join();
    });
    auto hookMany = [&] {
        for (int i = 0; i < 100; ++i)
        {
            auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            std::memcpy(page, kFunction, sizeof(kFunction));
            TestFn original = nullptr;
            wrong += !game::HookStart(reinterpret_cast<uintptr_t>(page), kFunction, 5,
                reinterpret_cast<const void*>(&WaitsHook), original) || !original || original(7) != 7;
            VirtualFree(page, 0, MEM_RELEASE);
        }
    };
    std::thread other(hookMany);
    hookMany();
    other.join();
    stop = true;
    for (std::thread& t : threads)
        t.join();
    CHECK(wrong == 0);
}

TEST(a_hook_has_its_original_before_the_first_call)
{
    // mov eax, 0; add eax, [esp+4]; ret
    static const uint8_t kFunction[] = {0xB8, 0, 0, 0, 0, 0x03, 0x44, 0x24, 0x04, 0xC3};
    // push [esp+4]; call <the function, 64 bytes back>; add esp, 4; ret
    static const uint8_t kCaller[] = {0xFF, 0x74, 0x24, 0x04, 0xE8, 0xB7, 0xFF, 0xFF, 0xFF, 0x83, 0xC4, 0x04, 0xC3};
    g_testNoOriginal = 0;
    int wrong = 0;
    for (int i = 0; i < 200; ++i)
    {
        auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        std::memcpy(page, kFunction, sizeof(kFunction));
        std::memcpy(page + 64, kCaller, sizeof(kCaller));
        const uintptr_t function = reinterpret_cast<uintptr_t>(page), call = function + 64 + 4;
        const void* hook = reinterpret_cast<const void*>(&TestHook);
        wrong += WrongWhileHooked(page + 64, [&] { return game::HookCall(call, hook, g_testOriginal) == function; });
        std::memcpy(page + 64, kCaller, sizeof(kCaller));
        wrong += WrongWhileHooked(page, [&] { return game::HookStart(function, kFunction, 5, hook, g_testOriginal); });
        TestFn before = g_testOriginal;
        wrong += game::HookStart(function, kFunction, 5, hook, g_testOriginal) || g_testOriginal != before;   // not as expected
        VirtualFree(page, 0, MEM_RELEASE);
    }
    CHECK(wrong == 0);
    CHECK(g_testNoOriginal == 0);
}

TEST(a_line_tells_which_variable_it_is_called_on)
{
    // Bot04.MoveToMarkerWithFade VStripMark4; Activate
    const uint8_t with[] = {0x1C, 0, 9, 0, 0x5D, 0x11, 4, 0, 1, 0, 'r', 3};
    const uint8_t without[] = {0, 0, 9, 0, 0x5D, 0x11, 4, 0, 1, 0, 'r', 3};
    CHECK(coop::LineCaller(with, 8) == 9);
    CHECK(coop::LineCaller(without, 8) == 0);
    CHECK(coop::LineCaller(with, 7) == 0);
    CHECK(coop::LineCaller(nullptr, 8) == 0);
}

TEST(a_list_only_shrinks_when_all_that_is_copied_fits)
{
    // the crash of 2026-12-24: room for 1,220, which became 610
    CHECK(coop::GameShrinksList(700, 1220) && !coop::ListMayShrink(700, 1220));
    CHECK(coop::GameShrinksList(2000, 4096) && !coop::ListMayShrink(2000, 4096));
    CHECK(coop::ListMayShrink(200, 1220) && coop::ListMayShrink(100, 4096));
    int past = 0, other = 0;
    for (uint32_t capacity = 0; capacity <= 5000; ++capacity)
        for (uint32_t size = 0; size <= capacity; ++size)
        {
            const bool may = coop::ListMayShrink(size, capacity);
            past += may && size && 2 * size - 1 > coop::ShrunkCapacity(capacity);   // the last entry taken out
            other += may && !coop::GameShrinksList(size, capacity);
            other += capacity <= 0x400 && may != coop::GameShrinksList(size, capacity);   // short lists as in the game
        }
    CHECK(past == 0);
    CHECK(other == 0);
}

TEST(the_strips_gates_are_missed_only_when_they_moved)
{
    const coop::GateDoor& middle = coop::kGateDoors[0];
    CHECK(!coop::IsGateMoved(middle, -36.68621f, 5284.4834f, 1009.8235f));
    CHECK(coop::IsGateMoved(middle, -631, -619, 1036));
    CHECK(coop::IsGateMoved(middle, -36.7f, 5284.5f, 1000));
}
