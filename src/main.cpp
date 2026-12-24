// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "nvse/PluginAPI.h"

#include "config.h"
#include "net/session.h"
#include "coop/activator_uses.h"
#include "coop/clock.h"
#include "coop/coop.h"
#include "coop/held_spot.h"
#include "coop/copy_kill.h"
#include "coop/vats_feel.h"
#include "coop/game_mode.h"
#include "coop/quests.h"
#include "coop/frame_parts.h"
#include "coop/threat.h"
#include "coop/reinforcements.h"
#include "coop/balance.h"
#include "coop/steer.h"
#include "coop/rtm_ini.h"
#include "speech.h"
#include "display.h"
#include "video_textures.h"
#include "voice_out.h"
#include "game/steam.h"
#include "crash.h"
#include "memory_watch.h"
#include "dll_blocker.h"
#include "dev/commands.h"
#include "dev/lab_channel.h"
#include "dev/lab_rows.h"
#include "dev/dump_game.h"
#include "dev/reg_watch.h"
#include "dev/second_copy.h"
#ifdef NVCOOP_LAB
#include "dev/focus_input.h"
#include "dev/heap_watch.h"
#include "dev/mem_map.h"
#include "dev/video_watch.h"
#include "dev/talk_lab.h"
#include "dev/test_documents.h"
#include "dev/test_mute.h"
#include "dev/test_window.h"
#endif
#include "coop/party_perks.h"
#include "coop/scripted_holds.h"
#include "game/addresses.h"
#include "game/far_cells.h"
#include "game/far_interior.h"
#include "game/heap_guard.h"
#include "game/physics_guard.h"
#include "game/sweep_check.h"
#include "game/second_world.h"
#include "game/scene_graph.h"
#include "game/shot_world.h"
#include "game/npc_takes.h"
#include "game/copy_doors.h"
#include "game/load_items.h"
#include "game/load_level.h"
#include "dev/half_loaded.h"
#include "dev/floor_watch.h"
#include "coop/container_guard.h"
#include "game/game.h"
#include "game/escape_menu.h"
#include "game/level_up.h"
#include "game/perk_menu.h"
#include "game/helmet_guard.h"
#include "game/attach_lock.h"
#include "game/own_body.h"
#include "game/weapon_wish.h"
#include "game/cell_lock.h"
#include "game/light_queue_guard.h"
#include "game/walk_guard.h"
#include "game/navmesh_guard.h"
#include "game/ground_guard.h"
#include "game/follower_guard.h"
#include "game/move_guard.h"
#include "game/area_warp.h"
#include "game/built_cells.h"
#include "game/form_ids.h"
#include "game/region_guard.h"
#include "game/combat_group_guard.h"
#include "game/body_swap_guard.h"
#include "game/copy_guard.h"
#include "game/weapon_guard.h"
#include "game/add_loop_guard.h"
#include "game/queue_loop_guard.h"
#include "game/model_loading.h"
#include "game/list_shrink_guard.h"
#include "game/door_guards.h"
#include "game/body_guard.h"
#include "game/idle_guard.h"
#include "game/patrol_guard.h"
#include "game/swim_table.h"
#include "game/script_guard.h"
#include "game/cell_wait.h"
#include "game/task_cancel.h"
#include "game/talk_end.h"
#include "game/texture_table.h"
#include "game/device_back.h"
#include "game/purge_guard.h"
#include "game/vertex_buffers.h"
#include "game/phys_watch.h"
#include "game/task_watch.h"
#include "game/water_list.h"
#include "game/witnesses.h"
#include "game/physics_list.h"
#include "game/child_finished.h"
#include "game/engine_guards.h"
#include "game/reload_guard.h"
#include "game/remove_all_items.h"
#include "game/inspector.h"
#include "game/mirror.h"
#include "game/mover.h"
#include "game/companions.h"
#include "game/containers.h"
#include "game/doors.h"
#include "game/locks.h"
#include "game/objects.h"
#include "game/onlookers.h"
#include "game/terminals.h"
#include "game/activations.h"
#include "game/box_answers.h"
#include "game/mines.h"
#include "game/havok.h"
#include "game/items.h"
#include "game/progress.h"
#include "game/dialogue.h"
#include "game/disguise.h"
#include "game/pickpocket.h"
#include "game/sleepwait.h"
#include "game/steam.h"
#include "game/quests.h"
#include "game/party_items.h"
#include "game/screen.h"
#include "game/npcs.h"
#include "game/shop_stock.h"
#include "game/standins.h"
#include "game/gates.h"
#include "game/triggers.h"
#include "game/friend_progress.h"
#include "log.h"
#include "version.h"
#include "plugin.h"
#include "mark_key.h"
#include "video.h"
#include "recorder_rows.h"

#include <algorithm>
#include <shlobj.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <future>
#include <map>
#include <set>
#include <utility>
#include <vector>

    PluginHandle g_handle = kPluginHandle_Invalid;
    coop::Coop& g_coop = *new coop::Coop;
    Config g_config;
    game::StandIns g_standIns;
    Speech g_speech;
    coop::SaveMode g_ourMode;
    VoiceOut g_voiceOut;
    game::Npcs g_npcs;
    game::Companions g_companions;
    game::Doors g_doors;
    game::Mines g_mines;
    game::Containers g_containers;
    game::WorldItems g_items;
    game::Quests g_quests;
    game::Objects g_objects;
    game::Terminals g_terminals;
    game::Activations g_activations;
    game::Progress g_progress;
    game::SleepWait g_sleepWait;
    game::Dialogue g_dialogue;
    game::Inspector g_inspector;
    game::Mirror g_mirror;
    coop::ScriptedHolds g_scriptedHolds;
    bool g_cutscene = false;
    bool g_waitForHostLoad = false;
    void FollowHostSaves(uint32_t now);
    void ServeFriendSaves();
    bool g_reportLoad = false;
    bool g_loadWatch = false;
    bool g_worldLoaded = false;
    bool g_waitingForIntro = false;
    bool g_startSoon = false;
    uint32_t g_nextIntroCheck = 0;
    coop::Pose g_travel;
    std::vector<uint32_t> g_bringFollowers;
    uint32_t g_bringUntil = 0;
    uint8_t g_travelLeader = 0;
    bool g_hasTravel = false;
    uint32_t g_travelAt = 0;
    int g_countdownLeft = 0;
    constexpr int kFollowSeconds = 4;
    dev::LabChannel g_lab;
    bool g_loadingSave = false;
#ifdef NVCOOP_LAB
    int g_labLoadStall = 0;   // seconds the next load stands still
#endif

    std::vector<uint32_t> g_notedMade;
    std::vector<std::pair<uint32_t, uint32_t>> g_notedLost;   // copies the game unloaded: ours and its base
    uint32_t g_nextMadeCheck = 0;
    // co-op characters noted as ours before a load, for the log
    std::vector<uint32_t> g_madeBeforeLoad;
    float MaxHitDistance() { return game::LoadedReach() * 1.5f; }

    coop::ThreatTable g_threats;
#ifdef NVCOOP_LAB
    uint32_t g_labZeroUntil = 0;
#endif

    coop::KillCredits g_killCredits;
    std::set<uint32_t> g_lootedBodies;
    struct PartyPerkForms
    {
        bool resolved = false;
        uint32_t perk[std::size(coop::kPartyPerks)] = {};
        uint32_t themsGoodEatinList = 0, certifiedTechList = 0;
    };
    PartyPerkForms g_partyPerkForms;
    uint32_t g_nextPartyPerks = 0, g_nextKillLoot = 0;
    uint8_t g_partyPerksLogged = 0xFF, g_othersPerksLogged = 0xFF;
    bool g_fovAfterLoad = false;

    struct HeldTo { uint8_t player; TESObjectREFR* target; uint32_t at; };
    std::map<uint32_t, HeldTo> g_forced;
    struct Fought { uint8_t player; uint32_t at; };
    constexpr uint32_t kTurnAgainMs = 2500;
    constexpr uint32_t kFoughtMs = 3000;
    constexpr uint32_t kTurnMs = 10000;    // how long an enemy's fight with the player it turns to is started again if it ends
    std::map<uint32_t, Fought> g_fought;   // the player each enemy near us last fought, in the host's game
    constexpr uint32_t kBackMs = 20000;    // how long after a revive the enemies of that fight can still be turned back
    std::map<uint32_t, uint32_t> g_downFights;   // enemies with a player down in their fight, and when last
    std::map<uint32_t, uint32_t> g_turning;   // enemies we turn to another player, and since when
    struct FriendKill { coop::CopyKill kill; uint32_t since = 0; uint8_t playerId = 0; };
    std::map<uint32_t, FriendKill> g_friendKills;
    constexpr size_t kMaxFriendKills = 64;
    constexpr uint32_t kFriendKillWaitMs = 1000;
    uint32_t g_nextThreatLook = 0;
    std::set<uint32_t> g_bodiesThinned;
    uint32_t g_nextThinLook = 0;
    coop::Reinforcements g_reinforcements;
    std::set<uint32_t> g_fightersSeen;
    std::vector<uint32_t> g_extras;
    uint32_t g_nextReinforceLook = 0;

    struct Tally { int count = 0; float damage = 0; void Add(float d) { ++count; damage += d; } };
    struct CombatTally
    {
        Tally sent;
        Tally applied;
        int ignored = 0;
        Tally hurt;
        Tally taken;
        Tally undone;
    } g_tally;
    uint32_t g_nextTallyAt = 0;

    bool g_openLoadMenu = false;
    std::vector<std::string> g_labChat;
namespace
{
    void LogCombat(uint32_t now)
    {
        if (!coop::IsDue(now, g_nextTallyAt))
            return;
        g_nextTallyAt = now + 10000;
        const CombatTally& t = g_tally;
        if (t.sent.count || t.applied.count || t.ignored || t.hurt.count || t.taken.count || t.undone.count)
        {
            TESObjectREFR* player = game::Player();
            LOG_INFO("Combat: sent %d hits (%.0f damage); applied %d friend hits (%.0f), ignored %d; passed on %d "
                "hits to friends (%.0f); took %d times (%.0f) from the host; undid %d hits (%.0f) from our copies; "
                "our health %.0f / %.0f", t.sent.count, t.sent.damage, t.applied.count, t.applied.damage, t.ignored,
                t.hurt.count, t.hurt.damage, t.taken.count, t.taken.damage, t.undone.count, t.undone.damage,
                game::Health(player), game::MaxHealth(player));
        }
        g_tally = {};
    }

}

    std::string PluginFolder()
    {
        char path[MAX_PATH];
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&PluginFolder), &self);
        GetModuleFileNameA(self, path, MAX_PATH);
        std::string folder(path);
        return folder.substr(0, folder.find_last_of("\\/") + 1);
    }

std::string PlayerSettingsPath() { return PluginFolder() + "..\\..\\config\\NVCoop.ini"; }

namespace
{

    std::string g_pausingMenus;

    std::string g_missingPlugins;

    bool PluginsMissing()
    {
        if (g_missingPlugins.empty())
            return false;
        game::ShowMessage("Co-op can't start: " + g_missingPlugins + (g_missingPlugins.find(',') == std::string::npos ?
            " isn't" : " aren't") + " installed (or didn't load). Co-op needs JIP LN NVSE, kNVSE and Real Time Menus "
            "in Fallout New Vegas\\Data\\NVSE\\Plugins. Install them, then restart the game.");
        return true;
    }

    std::vector<std::string> g_pausingKeys;
    bool g_rtmAsk = false;
    bool g_rtmAsked = false;
    bool g_rtmFixed = false;
    constexpr int kRtmQuestion = 0;

    std::string RtmIniPath() { return PluginFolder() + "RealTimeMenus.ini"; }

    bool ReadWholeFile(const std::string& path, std::string& text)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    }

    void CheckRealTimeMenus()
    {
        std::string text;
        g_pausingKeys = ReadWholeFile(RtmIniPath(), text) ? coop::RtmPausingMenus(text) :
            std::vector<std::string>{};
        g_pausingMenus.clear();
        for (const std::string& key : g_pausingKeys)
            g_pausingMenus += (g_pausingMenus.empty() ? "" : ", ") + key;
        g_rtmAsk = !g_pausingMenus.empty() && g_config.mode != Config::Mode::Off;
        if (g_rtmAsk)
            LOG_WARN("Real Time Menus pauses menus co-op needs running (%s): set them to 0 in RealTimeMenus.ini "
                "(the main menu offers to)", g_pausingMenus.c_str());
        else if (g_pausingMenus.empty())
            LOG_INFO("Real Time Menus: every menu keeps the game running");
    }

    void FixRealTimeMenus()
    {
        const std::string path = RtmIniPath();
        std::string text;
        if (!ReadWholeFile(path, text))
        {
            LOG_ERROR("Real Time Menus: couldn't read RealTimeMenus.ini to fix it");
            game::ShowMessage("Co-op couldn't open Real Time Menus' settings. Set " + g_pausingMenus + " to 0 in "
                "Fallout New Vegas\\Data\\NVSE\\Plugins\\RealTimeMenus.ini, then restart the game.");
            return;
        }
        const bool backedUp = CopyFileA(path.c_str(), (path + ".before-nvcoop").c_str(), TRUE) != 0;
        const DWORD copyError = backedUp ? 0 : GetLastError();
        if (!backedUp && copyError != ERROR_FILE_EXISTS)
            LOG_WARN("Real Time Menus: couldn't keep a copy of RealTimeMenus.ini (error %lu)", copyError);
        const std::string fixed = coop::RtmTurnOffPausing(text);
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(fixed.data(), static_cast<std::streamsize>(fixed.size()));
        }
        std::string check;
        if (!ReadWholeFile(path, check) || check != fixed || !coop::RtmPausingMenus(check).empty())
        {
            LOG_ERROR("Real Time Menus: writing RealTimeMenus.ini failed");
            game::ShowMessage("Co-op couldn't change Real Time Menus' settings. Set " + g_pausingMenus + " to 0 in "
                "Fallout New Vegas\\Data\\NVSE\\Plugins\\RealTimeMenus.ini, then restart the game.");
            return;
        }
        g_rtmFixed = true;
        LOG_INFO("Real Time Menus: set %s to 0 in RealTimeMenus.ini (old one: RealTimeMenus.ini.before-nvcoop%s); "
            "takes effect on the next start", g_pausingMenus.c_str(), backedUp ? "" : ", kept earlier");
        game::ShowMessage("Done. Restart the game for it to take effect.");
    }

    void AskRealTimeMenus()
    {
        if (g_rtmAsk && !g_worldLoaded && game::MainMenuMade() && !game::QuestionOpen())
        {
            g_rtmAsk = false;
            const std::string menus = coop::RtmMenusInWords(g_pausingKeys);
            g_rtmAsked = game::AskChoice("Real Time Menus is set to pause the game in " + menus + ". Co-op needs the "
                "game to keep running there. Turn that off? (It changes Data\\NVSE\\Plugins\\RealTimeMenus.ini, "
                "keeps a copy of the old one, and works after a restart.)", {"Fix it for me", "Not now"},
                kRtmQuestion);
            LOG_INFO("Main menu: asked to turn off Real Time Menus' pausing (%s)", menus.c_str());
        }
        if (!g_rtmAsked)
            return;
        const int choice = game::TakeChoice(kRtmQuestion);
        if (choice == -1)
            return;
        g_rtmAsked = false;
        if (choice == 0)
            FixRealTimeMenus();
        else
            LOG_INFO("Main menu: Real Time Menus left as it is (%s)", choice == 1 ? "not now" : "box never shown");
    }

    std::future<coop::ModList> g_modScan;
    constexpr int kModQuestion = 3;
    bool g_modAsked = false;

    void LogLoadOrder(const char* what, const std::vector<std::string>& plugins)
    {
        const size_t kPerLine = 20;
        for (size_t from = 0; from < plugins.size() || from == 0; from += kPerLine)
        {
            std::string list;
            for (size_t i = from; i < plugins.size() && i < from + kPerLine; ++i)
                list += (i > from ? ", " : "") + plugins[i];
            if (from == 0)
                LOG_INFO("%s (%zu): %s", what, plugins.size(), list.c_str());
            else
                LOG_INFO("  ... from %zu: %s", from + 1, list.c_str());
        }
    }

    coop::ModFolders ModFoldersNow()
    {
        char path[MAX_PATH];
        GetModuleFileNameA(nullptr, path, MAX_PATH);
        std::string game(path);
        game = game.substr(0, game.find_last_of("\\/") + 1);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[32];
        std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
            t.wMinute, t.wSecond);
        char* local = nullptr;
        size_t length = 0;
        std::string pluginsTxt;
        if (_dupenv_s(&local, &length, "LOCALAPPDATA") == 0 && local)
            pluginsTxt = std::string(local) + "\\FalloutNV\\plugins.txt";
        free(local);
        std::string manager = GetModuleHandleA("usvfs_x86.dll") ? "Mod Organizer 2" : "";
        return {game + "Data\\", game + "NVCoop Downloads\\", game + "NVCoop Backup\\" + stamp + "\\", pluginsTxt,
            manager};
    }

    struct JoinTarget
    {
        net::SteamId steam = 0;
        std::string address;
        std::string label;
        uint16_t port = 0;
    };
    JoinTarget g_joinTarget;

    std::string MyName()
    {
        if (g_config.name == "Player" && game::SteamReady() && !game::SteamName().empty())
            return game::SteamName();
        return g_config.name;
    }

    bool ConnectToHost(bool checkModsOnly)
    {
        if (g_joinTarget.steam)
        {
            if (!game::SteamReady())
                return false;
            auto steam = std::make_unique<net::SteamSession>(game::Steam());
            if (!steam->StartClient(g_joinTarget.steam))
                return false;
            g_coop.JoinOn(std::move(steam), MyName(), checkModsOnly);
            return true;
        }
        std::string address = g_joinTarget.address.empty() ? g_config.address : g_joinTarget.address;
        uint16_t port = g_joinTarget.port ? g_joinTarget.port : g_config.port;
        return g_coop.Join(address, port, MyName(), checkModsOnly);
    }

    enum class MenuCheck { NotYet, Scanning, Comparing, Done } g_menuCheck = MenuCheck::NotYet;
    std::future<coop::ModList> g_menuScan;
    coop::ModList g_menuMods;
    std::vector<std::string> g_menuPlugins;
    uint32_t g_nextMenuCheck = 0;
    bool g_menuMatched = false;

    bool g_joinClicked = false;
    bool g_toldUnreachable = false;

    void CheckModsAtMenu(uint32_t now)
    {
        if (g_config.mode != Config::Mode::Join || g_worldLoaded || g_loadingSave || g_menuCheck == MenuCheck::Done ||
            !coop::IsDue(now, g_nextMenuCheck))
            return;
        switch (g_menuCheck)
        {
        case MenuCheck::NotYet:
            if (g_menuMods.empty())
            {
                std::vector<std::string> plugins = game::LoadedMods();
                if (plugins.empty())
                    return;
                LogLoadOrder("Load order from the game's list", plugins);
                g_menuPlugins = plugins;
                std::string folder = PluginFolder();
                g_menuScan = std::async(std::launch::async, [plugins = std::move(plugins), folder,
                    data = ModFoldersNow().data]
                    { return coop::ScanMods(data, plugins, folder + "NVCoopModHashes.txt", "NVCoop.dll"); });
                g_menuCheck = MenuCheck::Scanning;
                return;
            }
            g_coop.SetMods(g_menuMods);
            g_coop.SetModFolders(ModFoldersNow());
            if (!ConnectToHost(true))
            {
                LOG_ERROR("Couldn't start comparing mods with %s", g_joinTarget.label.c_str());
                g_menuCheck = MenuCheck::Done;
                return;
            }
            g_menuCheck = MenuCheck::Comparing;
            return;
        case MenuCheck::Scanning:
            if (g_menuScan.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            g_menuMods = g_menuScan.get();
            g_menuCheck = MenuCheck::NotYet;
            return;
        case MenuCheck::Comparing:
            if (g_coop.ModsMatched())
            {
                g_menuCheck = MenuCheck::Done;
                g_menuMatched = true;
                if (g_joinClicked)
                    LoadOurMatch();
                else
                    game::Notify("Co-op: your mods match the host's. Load a save to join.", 5);
                return;
            }
            if (g_coop.GetFriendState() == coop::FriendState::Rejected)
            {
                g_coop.Stop();
                g_menuCheck = MenuCheck::Done;
                return;
            }
            if (g_coop.GetRole() != coop::Role::None && g_coop.GetFriendState() != coop::FriendState::Disconnected)
                return;
            g_coop.Stop();
            if (g_joinClicked && !g_toldUnreachable)
            {
                g_toldUnreachable = true;
                game::ShowMessage("Couldn't reach " + (g_joinTarget.label.empty() ? g_config.address : g_joinTarget.label) +
                    " yet. Trying again every 15 seconds: they need to be in a game with Host Co-op.");
            }
            LOG_INFO("Mods: comparing again in 15 s from the main menu");
            g_nextMenuCheck = now + 15000;
            g_menuCheck = MenuCheck::NotYet;
            return;
        case MenuCheck::Done:
            return;
        }
    }

    bool g_warnNoLargeAddress = false;

    constexpr int kHostWhoQuestion = 15;
    bool g_askedHostWho = false;
    void HostFor(bool byIp);

    void HostClicked()
    {
        if (PluginsMissing())
            return;
        g_askedHostWho = game::AskChoice("Who can join your game?", {"Steam friends", "Steam friends, and by IP address",
            "Cancel"}, kHostWhoQuestion);
    }

    void HostFor(bool byIp)
    {
        g_config.ipHosting = byIp;
        if (g_coop.GetRole() != coop::Role::None && !g_coop.InGame())
            g_coop.Stop();
        g_config.mode = Config::Mode::Host;
        g_menuCheck = MenuCheck::Done;
        g_joinClicked = false;
        LOG_INFO("Main menu: Host Co-op%s", byIp ? " (by IP too)" : "");
        if (HaveSaves())
            g_openLoadMenu = true;
        else
            game::ShowMessage("You're hosting co-op: start a new game. Friends can join once you're out of Doc "
                "Mitchell's house.");
    }

    void ShowAddresses()
    {
        if (!g_config.ipHosting || g_coop.GetRole() != coop::Role::Host)
        {
            game::ShowMessage("Joining by IP is off. To let friends join by IP address, pick \"Steam friends, and by IP "
                "address\" when you click Host Co-op.");
            return;
        }
        std::string list;
        for (const std::string& a : net::LocalAddresses())
            list += "\n" + a;
        game::ShowMessage("Friends joining by IP put one of these in JoinAddress (NVCoop.ini), port " +
            std::to_string(g_config.port) + " (UDP):" + (list.empty() ? std::string("\n(none found)") : list) +
            "\n\nOver the internet with port forwarding, it's your router's public address instead (search "
            "\"what is my IP\"). Don't show this on stream.");
    }

    constexpr int kJoinWhoQuestion = 5;
    constexpr int kJoinHowQuestion = 13;
    constexpr int kAddressQuestion = 14;
    bool g_askedWhoToJoin = false, g_askedHowToJoin = false, g_typingAddress = false;
    std::vector<JoinTarget> g_joinChoices;
    enum class JoinHow { SteamFriend, TypeAddress, LastAddress, LanCoop };
    constexpr const char* kLanCoopLabel = "LanCoop (NVCoop.ini's Address)";
    std::vector<JoinHow> g_howChoices;
    size_t g_addressShown = 0;

    void JoinClicked()
    {
        LOG_INFO("Main menu: Join Co-op");
        if (PluginsMissing())
            return;
        std::vector<std::string> buttons;
        g_howChoices.clear();
        if (g_config.lanCoop)
        {
            buttons.push_back(kLanCoopLabel);
            g_howChoices.push_back(JoinHow::LanCoop);
        }
        buttons.push_back("A Steam friend's game");
        g_howChoices.push_back(JoinHow::SteamFriend);
        buttons.push_back("By IP address");
        g_howChoices.push_back(JoinHow::TypeAddress);
        if (!g_config.joinAddress.empty())
        {
            buttons.push_back("The last IP address");
            g_howChoices.push_back(JoinHow::LastAddress);
        }
        buttons.push_back("Cancel");
        g_askedHowToJoin = game::AskChoice("Join how?", buttons, kJoinHowQuestion);
    }

    void JoinSteamFriend()
    {
        g_joinChoices.clear();
        for (const game::SteamFriend& f : game::HostingFriends())
            if (g_joinChoices.size() < 9)
                g_joinChoices.push_back({f.id, "", f.mode.empty() ? f.name : f.name + " (" + f.mode + ")"});
        if (g_joinChoices.empty())
        {
            game::ShowMessage(game::SteamReady() ? "None of your Steam friends are hosting co-op right now. (They "
                "need to be in a game, with Host Co-op.)" : "Joining a Steam friend needs Steam running and logged in. "
                "You can join by IP address instead.");
            return;
        }
        std::vector<std::string> buttons;
        for (const JoinTarget& t : g_joinChoices)
            buttons.push_back(t.label);
        buttons.push_back("Cancel");
        g_askedWhoToJoin = game::AskChoice("Join whose game?", buttons, kJoinWhoQuestion);
    }

    std::string AddressBoxText(size_t typed)
    {
        return "The host's address (an IP like 203.0.113.5, or 203.0.113.5:27960), hidden as you type:\n\n" +
            (typed ? std::string(typed, '*') : std::string("_")) + "\n\nEnter joins, Esc cancels.";
    }

    void StartAddressEntry()
    {
        if (!game::StartTextEntry())
        {
            game::ShowMessage("Couldn't take typing in the game (see NVCoop.log).");
            return;
        }
        g_typingAddress = true;
        g_addressShown = 0;
        game::AskChoice(AddressBoxText(0), {"Cancel"}, kAddressQuestion);
    }

    void JoinHost(const JoinTarget& target);

    void UpdateAddressEntry()
    {
        game::EntryState state = game::TextEntryState();
        int box = game::TakeChoice(kAddressQuestion);
        if (state == game::EntryState::Typing)
        {
            if (box != -1)
            {
                game::StopTextEntry();
                g_typingAddress = false;
                return;
            }
            size_t typed = game::TextEntryLength();
            if (typed != g_addressShown && game::MessageShows(AddressBoxText(g_addressShown)))
            {
                game::SetMessageText(AddressBoxText(typed));
                g_addressShown = typed;
            }
            return;
        }
        g_typingAddress = false;
        game::DropQuestion(kAddressQuestion);
        if (state != game::EntryState::Done)
        {
            game::StopTextEntry();
            return;
        }
        std::string text = game::TakeTextEntry(), host;
        uint16_t port = g_config.port;
        if (!net::ParseHostAddress(text, host, port))
        {
            game::ShowMessage("That isn't an address: type an IP like 203.0.113.5, or 203.0.113.5:27960.");
            return;
        }
        g_config.joinAddress = host;
        g_config.joinPort = port;
        std::string saved = port == g_config.port ? host : host + ":" + std::to_string(port);
        WritePrivateProfileStringA("Coop", "JoinAddress", saved.c_str(), (PluginFolder() + "NVCoop.ini").c_str());
        JoinHost({0, host, "the host by IP", port});
    }

    void JoinHost(const JoinTarget& target)
    {
        if (g_coop.GetRole() != coop::Role::None && !g_coop.InGame() && !g_coop.DownloadingMods())
            g_coop.Stop();
        g_config.mode = Config::Mode::Join;
        g_joinTarget = target;
        g_menuCheck = MenuCheck::NotYet;
        g_nextMenuCheck = 0;
        g_joinClicked = true;
        g_toldUnreachable = false;
        LOG_INFO("Main menu: joining %s", target.label.c_str());
        game::Notify(("Co-op: connecting to " + target.label + "...").c_str(), 3);
    }

    void MainMenuClicks()
    {
        AskRealTimeMenus();
        if (g_warnNoLargeAddress && !g_worldLoaded && game::MainMenuMade() && !game::QuestionOpen())
        {
            g_warnNoLargeAddress = false;
            game::ShowMessage("New Vegas is running without the 4GB patch, so it can run out of memory and crash "
                "(most often when alt-tabbing). Install the \"FNV 4GB Patcher\" (Nexus Mods), then start the game "
                "as before.");
        }
        if (g_openLoadMenu && !g_worldLoaded && !g_loadingSave)
        {
            g_openLoadMenu = false;
            game::OpenLoadMenu();
        }
        if (g_askedHostWho)
        {
            int who = game::TakeChoice(kHostWhoQuestion);
            if (who != -1)
            {
                g_askedHostWho = false;
                if (who == 0 || who == 1)
                    HostFor(who == 1);
            }
        }
        if (g_askedHowToJoin)
        {
            int how = game::TakeChoice(kJoinHowQuestion);
            if (how != -1)
            {
                g_askedHowToJoin = false;
                if (how >= 0 && how < static_cast<int>(g_howChoices.size()))
                    switch (g_howChoices[how])
                    {
                    case JoinHow::SteamFriend: JoinSteamFriend(); break;
                    case JoinHow::TypeAddress: StartAddressEntry(); break;
                    case JoinHow::LastAddress:
                        JoinHost({0, g_config.joinAddress, "the host by IP", g_config.joinPort});
                        break;
                    case JoinHow::LanCoop: JoinHost({0, g_config.address, kLanCoopLabel}); break;
                    }
            }
        }
        if (g_typingAddress)
            UpdateAddressEntry();
        int choice = g_askedWhoToJoin ? game::TakeChoice(kJoinWhoQuestion) : -1;
        if (choice < 0)
            return;
        g_askedWhoToJoin = false;
        if (choice < static_cast<int>(g_joinChoices.size()))
            JoinHost(g_joinChoices[choice]);
    }

    constexpr int kJoinQuestion = 4;
    std::vector<coop::JoinAsk> g_joinAsks;
    uint32_t g_openJoinAsk = 0;

    void AnswerJoinAsk(bool yes)
    {
        g_coop.AnswerJoin(g_openJoinAsk, yes);
        g_openJoinAsk = 0;
    }

    void AskAboutJoins()
    {
        for (coop::JoinAsk& ask : g_coop.TakeJoinAsks())
            g_joinAsks.push_back(std::move(ask));
        if (g_openJoinAsk)
        {
            int answer = game::TakeAnswer(kJoinQuestion);
            if (answer >= 0)
                AnswerJoinAsk(answer == 1);
        }
        if (g_openJoinAsk || g_joinAsks.empty() || game::QuestionOpen())
            return;
        coop::JoinAsk ask = g_joinAsks.front();
        g_joinAsks.erase(g_joinAsks.begin());
        if (!g_coop.StillAsking(ask.id))
            return;
        std::string text = ask.name + (ask.wantsFiles ? " wants to join, and needs some of your mod files first. Send "
            "them and let " + ask.name + " in?" : " wants to join. Let them in?");
        if (game::AskYesNo(text, kJoinQuestion))
            g_openJoinAsk = ask.id;
        else
            g_coop.AnswerJoin(ask.id, false);
    }

    constexpr int kQuitQuestion = 6;
    bool g_askedToQuit = false;
    bool g_quitSoon = false;

    constexpr int kProgressQuestion = 7;

    constexpr int kCompanionQuestion = 8;
    uint32_t g_companionAsked = 0;

    void AskAboutCompanion(uint32_t now)
    {
        if (uint32_t ref = g_dialogue.TakeCompanionAsk(); ref && !g_companionAsked)
        {
            uint8_t leader = 0;
            TESObjectREFR* ours = g_npcs.OurRefOf(ref);
            if (g_coop.CompanionLeader(ref, leader))
            {
                std::string name = ours && *game::Name(ours) ? game::Name(ours) : "Companion";
                std::string doing = leader == net::kCompanionWaiting ? "waiting" : leader == g_coop.MyPlayerId() ?
                    "following you" : "following " + g_coop.NameOf(leader);
                if (game::AskChoice(name + " (" + doing + ")", {"Follow me", "Wait here", "Trade", "Talk",
                    "Cancel"},
                    kCompanionQuestion))
                    g_companionAsked = ref;
            }
        }
        if (!g_companionAsked)
            return;
        int choice = game::TakeChoice(kCompanionQuestion);
        if (choice == -1)
            return;
        uint32_t ref = g_companionAsked;
        g_companionAsked = 0;
        if (choice == 0)
            g_coop.OrderCompanion(ref, net::CompanionOrderKind::FollowMe);
        else if (choice == 1)
            g_coop.OrderCompanion(ref, net::CompanionOrderKind::Wait);
        else if (choice == 2)
        {
            // the game's own trade line only works for our own companions, and here they aren't: the host's has them
            if (TESObjectREFR* ours = g_npcs.OurRefOf(ref))
                game::OpenContainerScreen(ours, game::kScreenCompanion);
        }
        else if (choice == 3)
        {
            g_dialogue.AllowTalk(ref, now + 15000);
            if (TESObjectREFR* ours = g_npcs.OurRefOf(ref))
                game::Activate(ours);
        }
    }
    uint32_t g_nextAnimLook = 0;

    void ShareFurnitureAnim(uint32_t now)
    {
        if (!coop::IsDue(now, g_nextAnimLook))
            return;
        g_nextAnimLook = now + 100;
        TESObjectREFR* me = game::Player();
        g_coop.SetMyAnim(g_coop.InGame() && me ? game::FurnitureAnim(me) : std::string());
    }

    bool g_progressShown = false;
    std::string g_progressText;
    uint32_t g_nextProgress = 0;
    std::string g_pendingResult;

    std::string ProgressText(bool widest, bool done)
    {
        const coop::ModDownload& d = g_coop.Download();
        uint64_t total = d.BytesTotal(), got = widest || done ? total : d.BytesDone();
        size_t files = d.FilesTotal(), file = widest || done ? files : d.Finished().size() + 1;
        if (file > files)
            file = files;
        char text[160];
        std::snprintf(text, sizeof(text), "%s the host's mods\n%.1f of %.1f MB (%u%%), file %zu of %zu",
            done ? "Got" : "Getting", got / 1048576.0, total / 1048576.0,
            total ? static_cast<unsigned>(got * 100 / total) : 100u, file, files);
        return text;
    }

    void StartedFixing()
    {
        if (!g_coop.DownloadingMods() || g_coop.Download().FilesTotal() == 0)
            return;
        g_progressText = ProgressText(true, false);
        g_progressShown = game::AskChoice(g_progressText, {"Cancel"}, kProgressQuestion);
        g_nextProgress = 0;
    }

    void ShowFixResult(const std::string& result)
    {
        if (result.find("Restart the game") != std::string::npos)
            g_askedToQuit = game::AskChoice(result, {"Quit the game", "Later"}, kQuitQuestion);
        else
            game::ShowMessage(result);
    }

    void FixMods(uint32_t now)
    {
        std::string question = g_coop.TakeModQuestion();
        if (!question.empty())
            g_modAsked = game::AskYesNo(question, kModQuestion);
        if (g_quitSoon)
        {
            g_quitSoon = false;
            LOG_INFO("Quitting, to load the mods just fetched");
            game::QuitGame();
        }
        int quit = g_askedToQuit ? game::TakeChoice(kQuitQuestion) : -1;
        if (quit >= 0)
        {
            g_askedToQuit = false;
            g_quitSoon = quit == 0;
        }
        int answer = g_modAsked ? game::TakeAnswer(kModQuestion) : -1;
        if (answer >= 0)
        {
            g_modAsked = false;
            g_coop.AnswerModFix(answer == 1);
            StartedFixing();
        }
        if (g_progressShown)
        {
            int clicked = game::TakeChoice(kProgressQuestion);
            if (clicked == game::kNeverShown)
            {
                g_progressShown = false;
                if (!g_pendingResult.empty())
                    ShowFixResult(std::exchange(g_pendingResult, std::string()));
            }
            else if (clicked >= 0)
            {
                g_progressShown = false;
                if (g_coop.DownloadingMods())
                {
                    LOG_INFO("Mods: the download was cancelled");
                    g_coop.CancelModFix();
                }
                else if (!g_pendingResult.empty())
                    ShowFixResult(std::exchange(g_pendingResult, std::string()));
            }
            else if (!g_pendingResult.empty() && game::MessageShows(g_progressText))
            {
                g_progressText = g_pendingResult.find("Restart the game") != std::string::npos ?
                    ProgressText(false, true) : "Couldn't get the host's mods";
                game::SetMessageText(g_progressText);
                game::SetMessageButton(0, "OK");
            }
            else if (g_coop.DownloadingMods() && coop::IsDue(now, g_nextProgress) &&
                game::MessageShows(g_progressText))
            {
                g_nextProgress = now + 250;
                g_progressText = ProgressText(false, false);
                game::SetMessageText(g_progressText);
            }
        }
        std::string result = g_coop.TakeModFixResult();
        if (!result.empty())
        {
            if (g_progressShown && game::MessageShows(g_progressText))
            {
                g_pendingResult = result;
                g_progressText = result.find("Restart the game") != std::string::npos ? ProgressText(false, true) :
                    "Couldn't get the host's mods";
                game::SetMessageText(g_progressText);
                game::SetMessageButton(0, "OK");
            }
            else if (g_progressShown)
            {
                g_pendingResult = result;
            }
            else
            {
                g_progressShown = false;
                ShowFixResult(result);
            }
            if (g_menuCheck == MenuCheck::Comparing)
                g_menuCheck = MenuCheck::Done;
        }
        if (answer == 0 && g_menuCheck == MenuCheck::Comparing)
            g_menuCheck = MenuCheck::Done;
    }

    void StartCoop()
    {
        if (PluginsMissing())
        {
            LOG_ERROR("Co-op not started: %s missing", g_missingPlugins.c_str());
            return;
        }
        if (!g_pausingMenus.empty())
            game::Notify(g_rtmFixed ? "Co-op: restart the game so Real Time Menus stops pausing menus" :
                "Co-op: Real Time Menus still pauses some menus (see NVCoop.log)");
        {
            bool esp = false;
            for (const std::string& mod : game::LoadedMods())
                esp = esp || _stricmp(mod.c_str(), "The Mod Configuration Menu.esp") == 0;
            const bool dll = GetModuleHandleW(L"MCM.dll") != nullptr;
            LOG_INFO("MCM: %s, MCM Extender (MCM.dll): %s", esp ? "active" : "MISSING", dll ? "loaded" : "MISSING");
            const char* missing = !esp && !dll ? "MCM and MCM Extender" : !esp ? "The Mod Configuration Menu" :
                "MCM Extender";
            if (!esp || !dll)
                game::Notify(("Co-op: install " + std::string(missing) + " for the co-op settings page").c_str());
        }
        game::RunConsoleLine("SetGameSetting fVATSTimeMult 1");
        LOG_INFO("VATS time while aiming: %s (1 = full speed)", game::Evaluate("GetGameSetting fVATSTimeMult").c_str());
        LOG_INFO("VATS: %d of its speed changes skipped (5 expected)", game::KeepVatsAtFullSpeed());
        LOG_INFO("VATS: playback camera %s", game::PlayVatsInOwnView() ? "in the player's own view" : "NOT changed (its call wasn't there)");
        LOG_INFO("Downed: the game's death playback %s", game::NoDeathPlaybackWhenDowned() ?
            "skipped while our player is downed" : "NOT changed (its call wasn't there)");
        for (const coop::vats::GameSetting& setting : coop::vats::kSettings)
        {
            char line[96];
            snprintf(line, sizeof(line), "SetGameSetting %s %g", setting.name, setting.value);
            game::RunConsoleLine(line);
            LOG_INFO("VATS: %s %s", setting.name, game::Evaluate((std::string("GetGameSetting ") + setting.name).c_str()).c_str());
        }
        std::vector<std::string> plugins = game::LoadOrder();
        LogLoadOrder("Load order", plugins);
        LOG_INFO("Load order from the game's list %s the script's", game::LoadedMods() == plugins ? "matches" : "DIFFERS from");
        std::string folder = PluginFolder();
        coop::ModFolders modFolders = ModFoldersNow();
        g_coop.SetModFolders(modFolders);
        if (!modFolders.manager.empty())
            LOG_INFO("Mods: run by %s (it sets the load order; co-op doesn't change it)", modFolders.manager.c_str());
        if (!g_menuMods.empty() && plugins == g_menuPlugins)
            g_modScan = std::async(std::launch::async, [mods = g_menuMods] { return mods; });
        else
            g_modScan = std::async(std::launch::async, [plugins = std::move(plugins), folder, data = modFolders.data]
                { return coop::ScanMods(data, plugins, folder + "NVCoopModHashes.txt", "NVCoop.dll"); });
    }

    void ConnectCoop()
    {
        coop::ModList mods = g_modScan.get();
        size_t hashed = 0;
        for (const net::ModFile& f : mods)
            hashed += f.hashed;
        LOG_INFO("Mods: %zu files (%zu fingerprinted; the base game's plugins by size, its archives by name)", mods.size(), hashed);
        g_coop.SetMods(std::move(mods));
        g_coop.SetQuestMods(coop::WithStoryMods(g_config.hostQuestMods, game::LoadOrder()));
        g_coop.SetAutoApprove(g_config.autoApproveJoins);
        const Config& config = g_config;
        switch (config.mode)
        {
        case Config::Mode::Off:
            LOG_INFO("Co-op is off (NVCoop.ini)");
            break;
        case Config::Mode::Menu:
            break;
        case Config::Mode::Host:
        {
            bool byIp = config.ipHosting || config.lanCoop;
            std::unique_ptr<net::SteamSession> steam;
            if (game::SteamReady())
            {
                steam = std::make_unique<net::SteamSession>(game::Steam());
                steam->StartHost(coop::kMaxFriends + 2);
            }
            if (steam && !byIp)
                g_coop.HostOn(std::move(steam), MyName());
            else if (steam)
            {
                if (!g_coop.HostBoth(config.port, std::move(steam), MyName()))
                {
                    LOG_WARN("Port %u is taken: hosting through Steam only", config.port);
                    steam = std::make_unique<net::SteamSession>(game::Steam());
                    steam->StartHost(coop::kMaxFriends + 2);
                    g_coop.HostOn(std::move(steam), MyName());
                }
            }
            else if (!byIp || !g_coop.Host(config.port, MyName()))
            {
                LOG_ERROR("Couldn't host: %s", byIp ? "the port is taken" :
                    "Steam isn't running or logged in (IpHosting=1 lets friends join by IP instead)");
                game::Notify("Co-op: couldn't host (see NVCoop.log)", 8);
            }
            if (config.ipHosting && g_coop.GetRole() == coop::Role::Host)
            {
                LOG_INFO("Joining by IP is on: port %u (UDP)", config.port);
                game::Notify("Co-op: friends can join by IP (your address: MCM > " NVCOOP_MOD_NAME " > Show My Address)", 8);
            }
            break;
        }
        case Config::Mode::Join:
            if (!ConnectToHost(false))
                LOG_ERROR("Couldn't start joining %s", g_joinTarget.label.c_str());
            break;
        case Config::Mode::Auto:
            if (!g_coop.Host(config.port, config.name))
            {
                LOG_INFO("Port %u is taken, so joining that game instead", config.port);
                if (!g_coop.Join("127.0.0.1", config.port, config.name + " 2"))
                    LOG_ERROR("Couldn't start joining");
            }
            break;
        }
    }

    void TryStartCoop()
    {
        if (g_coop.GetRole() != coop::Role::None || g_modScan.valid() || g_config.mode == Config::Mode::Off ||
            g_config.mode == Config::Mode::Menu)
        {
            g_waitingForIntro = false;
            return;
        }
        if (!game::IsPastIntro() || QuickStartBusy())
        {
            if (!g_waitingForIntro)
            {
                LOG_INFO("Co-op waits until the character is made and out of Doc Mitchell's house");
                game::Notify("Co-op starts once you've left Doc Mitchell's house");
            }
            g_waitingForIntro = true;
            return;
        }
        g_waitingForIntro = false;
        StartCoop();
    }

    void StopFightsWithNoOne(const std::vector<uint32_t>& leftover)
    {
        if (g_coop.GetRole() == coop::Role::None)
            return;
        int fighting = 0, forced = 0;
        std::vector<uint32_t> stopped = game::StopFightsWithNoTarget(fighting, forced, leftover);
        if (stopped.empty())
        {
            LOG_DEBUG("Load: %d nearby actors fighting, all with someone to fight", fighting);
            return;
        }
        std::string ids;
        for (size_t i = 0; i < stopped.size() && i < 8; ++i)
        {
            char id[12];
            snprintf(id, sizeof(id), i ? " %08X" : "%08X", stopped[i]);
            ids += id;
        }
        LOG_INFO("Load: stopped %zu fight(s) that came back with no one to fight (%s%s; %d fighting in all; %d needed "
            "their stop flag set directly)", stopped.size(), ids.c_str(), stopped.size() > 8 ? " ..." : "", fighting,
            forced);
    }

    void OnWorldLoaded()
    {
        g_partyWatch.Rebaseline(GetTickCount());
        if (g_coop.InGame())
            g_chatHistory.Add("--- Game loaded ---");
        if (g_teleportersHad > 0)
            g_teleportersHad = 0;
        if (int dragged = g_coop.Dragging(g_coop.MyPlayerId()); g_coop.InGame() && dragged >= 0)
            g_coop.Drag(static_cast<uint8_t>(dragged), false);
        g_fovAfterLoad = true;
        if (g_config.talkLogPreview)
        {
            g_config.EndTalkLogPreview(PlayerSettingsPath());
            LOG_INFO("Talk log: preview off (a game loaded)");
        }
        if (g_config.feedPreview)
        {
            g_config.EndFeedPreview(PlayerSettingsPath());
            LOG_INFO("Chat panel: preview off (a game loaded)");
        }
        g_forced.clear();
        g_fought.clear();
        g_turning.clear();
        g_downFights.clear();
        game::KeepNoTargets();
        g_threats.Clear();
        g_killCredits.Clear();
        g_friendKills.clear();
        g_fightersSeen.clear();
        g_bodiesThinned.clear();
        g_extras.clear();
        g_reinforcements.Reset();
        static int s_loggedGrid = 0;
        if (int grid = game::LoadedGrid(); grid != s_loggedGrid)
        {
            s_loggedGrid = grid;
            int buffer = game::ExteriorCellBuffer(), needed = (grid + 1) * (grid + 1);
            LOG_INFO("Range: the game loads %dx%d cells around the player (uGridsToLoad), so other players, NPCs, "
                "doors and items show within %.0f units (%.0f m); uExterior Cell Buffer %d", grid, grid,
                game::LoadedReach(), game::LoadedReach() * 0.01428f, buffer);
            if (buffer >= 0 && buffer < needed)
            {
                LOG_WARN("Range: uExterior Cell Buffer is %d; with uGridsToLoad %d it should be at least %d (in "
                    "Fallout.ini and FalloutPrefs.ini), or the game can crash", buffer, grid, needed);
                game::Notify(("Co-op: uGridsToLoad is " + std::to_string(grid) + " but uExterior Cell Buffer only " +
                    std::to_string(buffer) + "; set it to " + std::to_string(needed) + " or the game can crash").c_str(),
                    15);
            }
        }
        if (g_reportLoad)
        {
            g_reportLoad = false;
            g_coop.LoadedHostSave();
        }
        if (g_waitForHostLoad)
        {
            g_waitForHostLoad = false;
            game::SetPlayerControls(true);
        }
        CheckCrashReporter();
        if (!game::CompileScripts())
        {
            game::Notify("NVCoop couldn't start, see NVCoop.log");
            return;
        }
        StandAfterLoad();
        game::CheckMoverMap();
        if (!g_madeBeforeLoad.empty())
            LOG_DEBUG("Made characters after the load:%s", game::DescribeRefs(g_madeBeforeLoad).c_str());
        g_madeBeforeLoad.clear();
        std::vector<uint32_t> leftover = game::SavedMadeCharacters();
        StopFightsWithNoOne(leftover);
        // switched off and kept, never deleted: deleting them (at once, or later, or after bringing them to the player)
        // freed them while a cell still listed them, and the game crashed running that cell's scripts
        // (FalloutNV.exe+159456, +F154A, +117A). Parked as not reusable, so they stay noted as ours and the next load
        // switches them off again
        std::vector<uint32_t> kept;
        std::string ids;
        for (uint32_t id : leftover)
        {
            TESObjectREFR* ref = game::LookupRef(id);
            if (ref && game::IsActor(ref) && ref != game::Player())
            {
                game::SetEnabled(ref, false);
                game::Park(ref, 0);
                kept.push_back(id);
                char one[12];
                std::snprintf(one, sizeof(one), " %08X", id);
                ids += one;
            }
            else if (ref)
                LOG_INFO("Not switching off %08X: noted in the save as ours, but now it's something else", id);
        }
        if (!leftover.empty())
            LOG_INFO("Switched off %zu co-op character(s) left in the save (friends', copies of the host's NPCs; %zu "
                "listed); kept switched off, not deleted:%s", kept.size(), leftover.size(), ids.c_str());
        game::NoteMadeCharacters(kept);
        g_notedMade = kept;
        std::sort(g_notedMade.begin(), g_notedMade.end());
        g_notedLost = game::SavedLostCopies();
        if (!g_notedLost.empty())
        {
            std::map<uint32_t, game::Npcs::Lost> lost;
            for (const auto& [ref, base] : g_notedLost)
                lost[ref] = {base, 0};
            g_npcs.KnowLost(lost);
            LOG_INFO("NPCs: %zu copies of ours stand in places this save hasn't loaded; switched off once they load",
                lost.size());
        }
        g_worldLoaded = true;
        g_startSoon = true;
        g_nextIntroCheck = GetTickCount() + 1000;
    }

    void FollowGroup(uint32_t now)
    {
        if (!g_bringFollowers.empty())
        {
            coop::Pose me;
            if (game::GetPose(game::Player(), me) && me.space == g_travel.space)
            {
                for (uint32_t id : g_bringFollowers)
                    if (TESObjectREFR* follower = game::LookupRef(id); follower && !game::IsDead(follower))
                    {
                        game::MoveOnto(follower, game::Player());
                        LOG_INFO("Companions: brought %s (%08X) along", game::Name(follower), id);
                    }
                g_bringFollowers.clear();
            }
            else if (coop::IsDue(now, g_bringUntil))
                g_bringFollowers.clear();
        }
        coop::Pose to;
        uint8_t leader;
        if (g_coop.TakeTravel(to, leader))
        {
            g_travel = to;
            g_travelLeader = leader;
            g_hasTravel = true;
            g_travelAt = now + kFollowSeconds * 1000;
            g_countdownLeft = kFollowSeconds;
            LOG_INFO("%s went to place %08X; following in %d s", g_coop.NameOf(leader).c_str(), to.space,
                kFollowSeconds);
        }
        if (!g_hasTravel)
            return;
        std::string name = g_coop.NameOf(g_travelLeader);
        if (g_countdownLeft > 0 && coop::IsDue(now, g_travelAt - g_countdownLeft * 1000))
        {
            game::Notify(("Following " + name + " in " + std::to_string(g_countdownLeft)).c_str(), 0.9f);
            --g_countdownLeft;
        }
        if (!coop::IsDue(now, g_travelAt) || game::InMenu())
            return;
        g_hasTravel = false;
        if (!game::TravelTo(g_travel))
        {
            LOG_WARN("%s went to place %08X, which isn't a place in this game (mods differ?)", name.c_str(),
                g_travel.space);
            return;
        }
        LOG_INFO("Following %s to place %08X (%.0f, %.0f, %.0f)", name.c_str(), g_travel.space, g_travel.x,
            g_travel.y, g_travel.z);
        if (g_coop.GetRole() == coop::Role::Host)
        {
            g_bringFollowers = game::Followers();
            g_bringUntil = now + 30000;
        }
    }

    std::string PartyPerkNames(uint8_t perks)
    {
        std::string out;
        for (const coop::PartyPerkInfo& p : coop::kPartyPerks)
            if (perks & p.bit)
                out += (out.empty() ? "" : ", ") + std::string(p.name);
        return out.empty() ? "none" : out;
    }

    void UpdatePartyPerks(uint32_t now)
    {
        if (!g_partyPerkForms.resolved)
        {
            std::vector<std::string> order = game::LoadOrder();
            if (order.empty())
                return;
            g_partyPerkForms.resolved = true;
            auto resolve = [&](const char* file, uint32_t local) -> uint32_t {
                for (size_t i = 0; i < order.size() && i < 0xFF; ++i)
                    if (_stricmp(order[i].c_str(), file) == 0)
                        return static_cast<uint32_t>(i) << 24 | local;
                return 0;
            };
            for (size_t i = 0; i < std::size(coop::kPartyPerks); ++i)
                g_partyPerkForms.perk[i] = resolve(coop::kPartyPerks[i].file, coop::kPartyPerks[i].localId);
            g_partyPerkForms.themsGoodEatinList = resolve("OldWorldBlues.esm", game::ids::kThemsGoodEatinListLocal);
            g_partyPerkForms.certifiedTechList = resolve("LonesomeRoad.esm", game::ids::kCertifiedTechListLocal);
            LOG_INFO("Party perks: %08X %08X %08X %08X, lists %08X %08X", g_partyPerkForms.perk[0],
                g_partyPerkForms.perk[1], g_partyPerkForms.perk[2], g_partyPerkForms.perk[3],
                g_partyPerkForms.themsGoodEatinList, g_partyPerkForms.certifiedTechList);
        }
        game::UpdateLevelUpNote();
        bool host = g_coop.GetRole() == coop::Role::Host && g_coop.InGame();
        if (host && coop::IsDue(now, g_nextKillLoot))
        {
            g_nextKillLoot = now + 250;
            uint8_t own = g_coop.MyPartyPerks(), party = own;
            for (const auto& [id, perks] : g_coop.PartyPerks())
                party |= perks;
            for (uint32_t ref : g_killCredits.Recent(now))
            {
                TESObjectREFR* body = game::LookupRef(ref);
                if (!body || !game::IsDead(body))
                    continue;
                int player = g_killCredits.Died(ref, now);
                if (player < 0 || !g_lootedBodies.insert(ref).second)
                    continue;
                if (g_lootedBodies.size() > 512)
                    g_lootedBodies.clear();
                TESObjectREFR* killer = game::KillerOf(body);
                if (killer && killer != game::Player())
                {
                    LOG_INFO("Party perks: %08X died, killed by %08X (not a player): no extra loot", ref,
                        reinterpret_cast<TESForm*>(killer)->refID);
                    continue;
                }
                bool robot = game::IsCreatureType(body, 6);
                uint8_t lists = coop::KillLoot(party, own, killer == game::Player(), robot);
                LOG_INFO("Party perks: %08X died (player %d's kill; the game's killer: %s; %s): %s", ref, player,
                    killer ? "our player" : "none", robot ? "a robot" : "not a robot",
                    lists ? PartyPerkNames(lists).c_str() : "no extra loot");
                if ((lists & coop::kThemsGoodEatin) && g_partyPerkForms.themsGoodEatinList)
                    game::ChangeItem(body, g_partyPerkForms.themsGoodEatinList, 1);
                if ((lists & coop::kCertifiedTech) && g_partyPerkForms.certifiedTechList)
                    game::ChangeItem(body, g_partyPerkForms.certifiedTechList, 1);
            }
        }
        if (!coop::IsDue(now, g_nextPartyPerks))
            return;
        g_nextPartyPerks = now + 1000;
        uint8_t own = 0;
        for (size_t i = 0; i < std::size(coop::kPartyPerks); ++i)
            if (g_partyPerkForms.perk[i] && game::PlayerPerkRank(g_partyPerkForms.perk[i]) > 0)
                own |= coop::kPartyPerks[i].bit;
        g_coop.SetMyPartyPerks(own);
        uint8_t others = 0;
        if (g_coop.InGame())
            for (const auto& [id, perks] : g_coop.PartyPerks())
                others |= perks;
        if (own != g_partyPerksLogged || others != g_othersPerksLogged)
        {
            g_partyPerksLogged = own;
            g_othersPerksLogged = others;
            std::string who;
            if (g_coop.InGame())
                for (const auto& [id, perks] : g_coop.PartyPerks())
                    who += " " + g_coop.NameOf(id) + ": " + PartyPerkNames(perks) + ";";
            LOG_INFO("Party perks: ours %s; others':%s", PartyPerkNames(own).c_str(),
                who.empty() ? " none" : who.c_str());
        }
        std::vector<uint32_t> greyed;
        for (size_t i = 0; i < std::size(coop::kPartyPerks); ++i)
            if ((others & ~own & coop::kPartyPerks[i].bit) && g_partyPerkForms.perk[i])
                greyed.push_back(g_partyPerkForms.perk[i]);
        game::SetPerksTakenByOthers(greyed);
        struct Odds { uint32_t global; uint8_t bit; float perkValue; };
        const Odds odds[] = {{game::ids::kScroungerOdds, coop::kScrounger, game::ids::kScroungerValue},
            {game::ids::kFortuneFinderOdds, coop::kFortuneFinder, game::ids::kFortuneFinderValue},
            {game::ids::kFortuneFinderChangeOdds, coop::kFortuneFinder, game::ids::kFortuneFinderValue}};
        for (const Odds& o : odds)
        {
            float current = 0;
            if (!game::GlobalNumber(o.global, current))
                continue;
            float target = coop::OddsTarget((own & o.bit) != 0, host && (others & o.bit), current, o.perkValue,
                game::ids::kOddsFileValue);
            if (target < 0)
                continue;
            game::SetGlobalNumber(o.global, target);
            LOG_INFO("Party perks: global %08X %.0f -> %.0f (%s)", o.global, current, target,
                target == o.perkValue ? "the party's perk" : "nobody here has the perk");
        }
    }

    void KillFriendsKills(uint32_t now)
    {
        if (g_friendKills.empty() || game::AiThreadsRunning())
            return;
        for (auto it = g_friendKills.begin(); it != g_friendKills.end();)
        {
            TESObjectREFR* npc = game::LookupRef(it->first);
            if (!npc || !game::IsActor(npc))
            {
                it = g_friendKills.erase(it);
                continue;
            }
            bool dead = game::IsDead(npc);
            if (!dead && now - it->second.since < kFriendKillWaitMs)
            {
                ++it;
                continue;
            }
            coop::CopyKill& kill = it->second.kill;
            switch (kill.Step(now, dead))
            {
            case coop::CopyKill::Do::Unprotect:
                game::Unprotect(npc);
                LOG_INFO("Hits: %s (%08X) died of a friend's hit in their game but lives here (life state %d); killing it "
                    "(try %d of %d)", game::Name(npc), it->first, game::LifeState(npc), kill.Tries(),
                    coop::CopyKill::kMaxTries);
                break;
            case coop::CopyKill::Do::Kill:
                // the friend's kill pays here, where XP, karma and kills are decided
                game::KillByPlayer(npc, g_standIns.Character(it->second.playerId));
                break;
            case coop::CopyKill::Do::GiveUp:
                LOG_WARN("Hits: %s (%08X) doesn't stay dead here; left alone", game::Name(npc), it->first);
                it = g_friendKills.erase(it);
                continue;
            default:
                break;
            }
            if (dead)
            {
                if (kill.Tries() > 0)
                    LOG_INFO("Hits: %s (%08X) dead here too", game::Name(npc), it->first);
                it = g_friendKills.erase(it);
                continue;
            }
            ++it;
        }
    }

    void ApplyFriendHit(const coop::HitReport& hit)
    {
        TESObjectREFR* by = g_standIns.Character(hit.playerId);
        TESObjectREFR* target = game::LookupRef(hit.targetRef);
        coop::Pose at, from;
        bool ok = by && game::IsActor(target) && target != game::Player() && !g_standIns.IsStandIn(target) &&
            game::GetPose(target, at) && game::GetPose(by, from) && at.space == from.space;
        if (ok && game::IsTeammate(target))
        {
            LOG_DEBUG("Player %u hit our companion %08X: no friendly fire in the party", hit.playerId, hit.targetRef);
            return;
        }
        float dx = at.x - from.x, dy = at.y - from.y, dz = at.z - from.z;
        if (!ok || dx * dx + dy * dy + dz * dz > MaxHitDistance() * MaxHitDistance())
        {
            LOG_INFO("Ignored a hit from player %u on %08X", hit.playerId, hit.targetRef);
            ++g_tally.ignored;
            return;
        }
        g_tally.applied.Add(hit.damage);
        LOG_DEBUG("Player %u hit %08X for %.1f", hit.playerId, hit.targetRef, hit.damage);
        g_killCredits.Hit(hit.targetRef, hit.playerId, GetTickCount());
        // a hit that kills here is our player's kill: the party's XP, karma, kill counts and reputation are decided
        // in our game, and a death from damage alone pays nothing
        if (!game::IsDead(target) && hit.damage >= game::Health(target) && !game::IsEssential(target))
        {
            LOG_DEBUG("Player %u's hit kills %08X (%.1f of %.1f health): our player's kill here", hit.playerId,
                hit.targetRef, hit.damage, game::Health(target));
            game::KillByPlayer(target, by);
        }
        else
            game::ApplyHit(target, by, hit.damage);
        g_threats.Hurt(hit.targetRef, hit.playerId, hit.damage, GetTickCount());
        if (hit.killed && g_friendKills.size() < kMaxFriendKills)
            g_friendKills.try_emplace(hit.targetRef, FriendKill{{}, GetTickCount(), hit.playerId});
    }

    std::string LabStatus()
    {
        char out[400];
        coop::Pose me;
        TESObjectREFR* player = game::Player();
        bool here = g_worldLoaded && game::GetPose(player, me);
        const char* role = g_coop.GetRole() == coop::Role::Host ? "hosting" :
            g_coop.GetRole() == coop::Role::Friend ? (g_coop.InGame() ? "joined" : "joining") : "off";
        if (!here)
        {
            std::snprintf(out, sizeof(out), "world %s; co-op %s", g_loadingSave ? "loading" : "not loaded", role);
            return out;
        }
        std::snprintf(out, sizeof(out), "world loaded%s; co-op %s (%zu others); player at %.0f %.0f %.0f facing "
            "%.0f deg in %08X; health %.0f / %.0f", game::InMenu() ? " (a menu is open)" : "", role,
            g_coop.Remotes().size(), me.x, me.y, me.z, me.heading * 57.2957795f, me.space, game::Health(player),
            game::MaxHealth(player));
        if (uint8_t locked = game::PlayerDisabledControls())
            std::snprintf(out + std::strlen(out), sizeof(out) - std::strlen(out), "; controls locked %02X", locked);
        for (const auto& [id, remote] : g_coop.Remotes())
        {
            coop::Pose at;
            if (game::GetPose(g_standIns.Character(id), at))
                std::snprintf(out + std::strlen(out), sizeof(out) - std::strlen(out), "; player %u at %.0f %.0f %.0f", id,
                    at.x, at.y, at.z);
        }
        return out;
    }

    void FollowPlayerSettings(uint32_t now)
    {
        static uint32_t s_nextLook = 0;
        static FILETIME s_written = {};
        if (!coop::IsDue(now, s_nextLook))
            return;
        s_nextLook = now + 2000;
        WIN32_FILE_ATTRIBUTE_DATA data;
        if (!GetFileAttributesExA(PlayerSettingsPath().c_str(), GetFileExInfoStandard, &data) ||
            CompareFileTime(&data.ftLastWriteTime, &s_written) == 0)
            return;
        bool first = s_written.dwLowDateTime == 0 && s_written.dwHighDateTime == 0;
        s_written = data.ftLastWriteTime;
        if (first)
            return;
        bool showedAddress = g_config.showAddress;
        g_config.LoadPlayer(PlayerSettingsPath());
        if (g_config.showAddress && !showedAddress)
            ShowAddresses();
        coop::SaveMode switches = coop::ModeFromSwitches(g_config.coopBalanced, g_config.friendlyFire);
        if (!(switches == g_ourMode))
        {
            g_ourMode = switches;
            LOG_INFO("Mode: %s (changed in the menu)", coop::Describe(g_ourMode).c_str());
        }
        LOG_INFO("Settings: changed in the menu (chat %d, key %d, speech %d at %d%%, voice %d/%d pitch %d speed %d "
            "effect %d, voice chat %d key %d mode %d at %d%%, radio %d, desync notices %d, pings %d key %d sound %d icons %d)", g_config.chat,
            g_config.chatKey, g_config.chatSpeech, g_config.chatSpeechVolume, g_config.voice, g_config.voiceVariant,
            g_config.voicePitch, g_config.voiceSpeed, g_config.voiceEffect, g_config.voiceChat, g_config.voiceChatKey,
            g_config.voiceChatMode, g_config.voiceChatVolume, g_config.syncRadio, g_config.desyncNotices, g_config.pings,
            g_config.pingKey, g_config.pingSound, g_config.pingIcons);
    }

    double QpcMs(const LARGE_INTEGER& from, const LARGE_INTEGER& to)
    {
        static LARGE_INTEGER s_freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
        return 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(s_freq.QuadPart);
    }

    void LetGo(uint32_t enemy)
    {
        game::KeepTarget(enemy, nullptr);
        if (g_forced.erase(enemy))
            game::ForceTarget(game::LookupRef(enemy), nullptr);
    }

    void UpdateFighting(uint32_t now)
    {
        bool friendGame = g_coop.InGame() && g_coop.GetRole() == coop::Role::Friend;
        bool fighting = friendGame && g_coop.HostSaysFighting();
        static bool s_held = false;
        if (fighting != s_held)
            LOG_INFO("Level up: %s", fighting ? "enemies are going for us in the host's game; any level-up waits" :
                "no enemies going for us; a level-up can show");
        s_held = fighting;
        game::HoldLevelUp(fighting);
        game::TellOwnQuests(fighting, g_coop.InGame() && g_downed);

        static uint32_t s_nextLook = 0;
        if (g_coop.GetRole() != coop::Role::Host || !g_coop.InGame() || !coop::IsDue(now, s_nextLook))
            return;
        s_nextLook = now + 500;
        std::map<uint8_t, int> enemies;
        std::vector<TESObjectREFR*> actors;
        game::NearbyActors(actors);
        for (TESObjectREFR* a : actors)
        {
            if (a == game::Player() || g_standIns.IsStandIn(a) || game::IsDead(a) || game::IsTeammate(a))
                continue;
            if (uint32_t target = game::CombatTarget(a))
                if (int id = target == game::RefId(game::Player()) ? coop::kHostPlayerId :
                    g_standIns.PlayerIdOf(game::LookupRef(target)); id >= 0)
                {
                    ++enemies[static_cast<uint8_t>(id)];
                    g_fought[game::RefId(a)] = {static_cast<uint8_t>(id), now};
                }
        }
        for (const auto& [id, remote] : g_coop.Remotes())
            g_coop.SetFighting(id, enemies.count(id) > 0);
    }

    void UpdateThreats(uint32_t now, const coop::Pose& me)
    {
        bool hosting = g_coop.GetRole() == coop::Role::Host && g_coop.InGame();
        for (auto it = g_forced.begin(); it != g_forced.end();)
        {
            uint8_t player = it->second.player;
            TESObjectREFR* character = !hosting ? nullptr : player == coop::kHostPlayerId ? game::Player() :
                g_coop.Remotes().count(player) ? g_standIns.Character(player) : nullptr;
            if (character && character == it->second.target)
            {
                ++it;
                continue;
            }
            game::KeepTarget(it->first, nullptr);
            game::ForceTarget(game::LookupRef(it->first), nullptr);
            it = g_forced.erase(it);
        }
        if (!hosting)
        {
            g_threats.Clear();
            game::KeepNoTargets();
            return;
        }
        if (!coop::IsDue(now, g_nextThreatLook))
            return;
        g_nextThreatLook = now + 1000;
        for (uint32_t enemy : g_threats.Stale(now))
        {
            LetGo(enemy);
            g_threats.Forget(enemy);
        }
        // an enemy whose player goes down turns to one who stands. The game either has it go on at the one who is down or
        // ends its fight, so those are weighed too, hurt or not, and their fight is started again
        auto isDown = [](uint8_t id) {
            auto remote = g_coop.Remotes().find(id);
            return id == coop::kHostPlayerId ? g_downed : remote != g_coop.Remotes().end() && remote->second.Downed();
        };
        // those already on one who stands are weighed as well, so they can go back to the other after a revive
        bool someoneDown = g_downed || std::any_of(g_coop.Remotes().begin(), g_coop.Remotes().end(),
            [](const auto& r) { return r.second.Downed(); });
        for (auto it = g_fought.begin(); it != g_fought.end();)
        {
            if (now - it->second.at > kFoughtMs)
            {
                it = g_fought.erase(it);
                continue;
            }
            if (someoneDown)
                g_threats.Fights(it->first, now);
            if (isDown(it->second.player))
                g_turning[it->first] = now;
            ++it;
        }
        std::erase_if(g_turning, [&](const auto& t) { return now - t.second > kTurnMs; });
        std::erase_if(g_downFights, [&](const auto& d) { return now - d.second > kBackMs; });
        for (uint32_t enemy : g_threats.Enemies())
        {
            TESObjectREFR* e = game::LookupRef(enemy);
            coop::Pose at;
            if (!e || game::IsDead(e) || !game::GetPose(e, at))
            {
                LetGo(enemy);
                g_threats.Forget(enemy);
                continue;
            }
            uint32_t fightsRef = game::CombatTarget(e);
            bool fights = fightsRef != 0;
            if (game::IsTeammate(e) || !fights)
                LetGo(enemy);
            if (game::IsTeammate(e) || (!fights && !g_turning.count(enemy)))
                continue;
            // whoever wears the armour of its side is left out, unless it fights them already
            auto spared = [&](TESObjectREFR* who) { return game::RefId(who) != fightsRef && game::OnTheirSide(e, who); };
            std::vector<coop::ThreatTable::Player> players;
            if (me.space == at.space)
                players.push_back({coop::kHostPlayerId, std::hypot(me.x - at.x, me.y - at.y), g_downed,
                    spared(game::Player())});
            for (const auto& [id, remote] : g_coop.Remotes())
            {
                coop::Pose them;
                TESObjectREFR* who = g_standIns.Character(id);
                if (who && game::GetPose(who, them) && them.space == at.space)
                    players.push_back({id, std::hypot(them.x - at.x, them.y - at.y), remote.Downed(), spared(who)});
            }
            int pick = g_threats.Pick(enemy, players, now);
            if (pick < 0)
            {
                LetGo(enemy);
                continue;
            }
            int from = fightsRef == game::RefId(game::Player()) ? coop::kHostPlayerId :
                g_standIns.PlayerIdOf(game::LookupRef(fightsRef));
            TESObjectREFR* target = pick == coop::kHostPlayerId ? game::Player() :
                g_standIns.Character(static_cast<uint8_t>(pick));
            // while one of them is down, and for a while after so it can go back to them, the game's own pick is
            // overruled too: a hostile enemy goes on at whom it fights otherwise. Else it is weighed as ever
            if (std::any_of(players.begin(), players.end(), [](const auto& p) { return p.downed; }))
                g_downFights[enemy] = now;
            bool overrule = g_downFights.count(enemy) > 0;
            game::KeepTarget(enemy, overrule ? target : nullptr);
            auto held = g_forced.find(enemy);
            if (held != g_forced.end() && held->second.player == pick &&
                (!overrule || from < 0 || from == pick || now - held->second.at < kTurnAgainMs))
                continue;
            if (!target)
                continue;
            game::ForceTarget(e, target);
            // the stop can end the new fight too: looked at again soon
            if (fights && fightsRef != game::RefId(target) && overrule)
            {
                g_turning[enemy] = now;
                g_nextThreatLook = now + 250;
            }
            g_forced[enemy] = HeldTo{static_cast<uint8_t>(pick), target, now};
            LOG_DEBUG("Threat: %08X %s goes for %s", enemy, game::Name(e),
                pick == coop::kHostPlayerId ? "the host" : g_coop.NameOf(static_cast<uint8_t>(pick)).c_str());
        }
    }

}

    constexpr int kModeQuestion = 11;
    bool g_modeAsked = false;
    bool g_hardcoreAsked = false;
    void AskSwitches()
    {
        if (!g_config.askMode)
            return LOG_INFO("Mode: not asked (AskMode=0): %s", coop::Describe(g_ourMode).c_str());
        game::AskChoice("A new game: turn on any co-op settings?\n\nCo-op balanced: harder and made for a group "
            "(smarter enemies, scarcer supplies, slower leveling). Leave it off if you use mods that change the game's "
            "balance.\nFriendly fire: players can hurt each other.\n\nThe host's settings count for everyone. Change "
            "them any time in the Mod Configuration Menu (" NVCOOP_MOD_NAME ").", coop::SaveModeButtons(), kModeQuestion);
        g_modeAsked = true;
        LOG_INFO("Mode: asked (a new game; now %s)", coop::Describe(g_ourMode).c_str());
    }
    void PickSwitches(const coop::SaveMode& picked)
    {
        g_config.coopBalanced = picked.mode == coop::GameMode::Balanced;
        g_config.friendlyFire = picked.friendlyFire;
        g_config.WriteSwitches(PlayerSettingsPath());
        g_ourMode = picked;
        LOG_INFO("Mode: %s (picked; kept in the MCM page's settings)", coop::Describe(g_ourMode).c_str());
    }
    coop::SaveMode EffectiveMode()
    {
        return g_coop.GetRole() == coop::Role::Friend && g_coop.InGame() ? g_coop.SessionMode() : g_ourMode;
    }

    void UpdateLootThinning(uint32_t now)
    {
        if (g_coop.GetRole() == coop::Role::Friend || EffectiveMode().mode != coop::GameMode::Balanced ||
            !coop::IsDue(now, g_nextThinLook))
            return;
        g_nextThinLook = now + 1000;
        if (g_bodiesThinned.size() > 4096)
            g_bodiesThinned.clear();
        std::vector<TESObjectREFR*> actors;
        game::NearbyActors(actors);
        for (TESObjectREFR* a : actors)
        {
            uint32_t id = game::RefId(a);
            if (a == game::Player() || !game::IsDead(a) || g_standIns.IsStandIn(a) || g_bodiesThinned.count(id) ||
                game::InventoryBusy(a))
                continue;
            g_bodiesThinned.insert(id);
            if (game::IsGeneric(a))
            {
                int gone = game::ThinAmmo(a, static_cast<int>(coop::CoopBalance().bodyAmmoKept * 100 + 0.5f));
                LOG_DEBUG("Balance: %08X %s's body keeps %.0f%% of its ammo (%d rounds taken)", id, game::Name(a),
                    coop::CoopBalance().bodyAmmoKept * 100, gone);
            }
        }
    }

    void UpdateReinforcements(uint32_t now)
    {
        if (g_coop.GetRole() != coop::Role::Host || !g_coop.InGame() || !coop::IsDue(now, g_nextReinforceLook))
            return;
        int players = 1 + static_cast<int>(g_coop.Remotes().size());
        g_nextReinforceLook = now + 1000;
        if (g_fightersSeen.size() > 4096)
            g_fightersSeen.clear();
        constexpr float kClearDistance = 6000;
        int alive = 0;
        for (auto it = g_extras.begin(); it != g_extras.end();)
        {
            TESObjectREFR* e = game::LookupRef(*it);
            if (!e)
            {
                it = g_extras.erase(it);
                continue;
            }
            coop::Pose at, p;
            bool seen = false;
            if (game::GetPose(e, at))
            {
                seen = game::GetPose(game::Player(), p) && p.space == at.space &&
                    std::hypot(p.x - at.x, p.y - at.y) < kClearDistance;
                for (const auto& [pid, remote] : g_coop.Remotes())
                {
                    TESObjectREFR* who = g_standIns.Character(pid);
                    seen = seen || (who && game::GetPose(who, p) && p.space == at.space &&
                        std::hypot(p.x - at.x, p.y - at.y) < kClearDistance);
                }
            }
            if (!seen)
            {
                LetGo(*it);
                g_threats.Forget(*it);
                LOG_DEBUG("Bigger fights: extra %08X cleared away (%s)", *it, game::IsDead(e) ? "dead" : "left behind");
                game::RemoveWorldItem(e);
                it = g_extras.erase(it);
                continue;
            }
            alive += !game::IsDead(e);
            ++it;
        }
        if (players < 2 || EffectiveMode().mode != coop::GameMode::Balanced)
            return;
        std::vector<TESObjectREFR*> actors;
        game::NearbyActors(actors);
        TESObjectREFR *copyOf = nullptr, *copyTarget = nullptr;
        for (TESObjectREFR* a : actors)
        {
            uint32_t id = game::RefId(a);
            if (a == game::Player() || g_standIns.IsStandIn(a) || game::IsDead(a))
                continue;
            bool seen = g_fightersSeen.count(id) != 0;
            if (seen && (copyOf || !g_reinforcements.Owed()))
                continue;
            uint32_t targetId = game::CombatTarget(a);
            TESObjectREFR* target = targetId ? game::LookupRef(targetId) : nullptr;
            if (!target || (target != game::Player() && !g_standIns.IsStandIn(target)))
                continue;
            bool generic = game::IsGeneric(a);
            if (!seen)
            {
                g_fightersSeen.insert(id);
                LOG_DEBUG("Bigger fights: %08X %s fights one of us (%s)", id, game::Name(a),
                    generic ? "generic" : "named: no extras");
                if (generic)
                    g_reinforcements.EnemyJoined(players);
            }
            if (generic)
            {
                copyOf = a;
                copyTarget = target;
            }
        }
        if (copyOf && g_reinforcements.Take(alive))
            if (TESObjectREFR* made = game::PlaceExtraEnemy(copyOf, copyTarget))
            {
                g_extras.push_back(game::RefId(made));
                g_fightersSeen.insert(game::RefId(made));
                LOG_INFO("Bigger fights: an extra %s (%08X) joins, behind %08X (%d players, %d extras alive)",
                    game::Name(made), game::RefId(made), game::RefId(copyOf), players, alive + 1);
            }
    }

    void UpdateBalance()
    {
        static int s_applied = -1;
        if (!g_worldLoaded || g_loadingSave)
            return;
        int balanced = EffectiveMode().mode == coop::GameMode::Balanced ? 1 : 0;
        if (balanced == s_applied || (s_applied == -1 && !balanced))
        {
            s_applied = s_applied == -1 ? 0 : s_applied;
            return;
        }
        if (game::ApplyBalance(balanced ? &coop::CoopBalance() : nullptr))
            s_applied = balanced;
    }

    void UpdateSaveMode()
    {
        if (g_modeAsked)
        {
            int choice = game::TakeChoice(kModeQuestion);
            if (choice != -1)
            {
                g_modeAsked = false;
                coop::SaveMode picked = coop::SaveModeFromButton(choice);
                if (picked.mode != coop::GameMode::Unset)
                    PickSwitches(picked);
            }
        }
        if (g_coop.GetRole() == coop::Role::Host)
            g_coop.SetSessionMode(g_ourMode);
        static coop::SaveMode s_hostMode;
        static bool s_wasIn = false;
        bool in = g_coop.GetRole() == coop::Role::Friend && g_coop.InGame();
        if (in && s_wasIn && !(g_coop.SessionMode() == s_hostMode))
        {
            game::Notify(("Co-op: the host's settings are now " + coop::Describe(g_coop.SessionMode())).c_str());
            LOG_INFO("Mode: shown to the player: the host's settings are now %s",
                coop::Describe(g_coop.SessionMode()).c_str());
        }
        s_hostMode = g_coop.SessionMode();
        s_wasIn = in;
    }

namespace
{

    void CrashAtExit()
    {
        LOG_WARN("Lab: crashing as the game closes; Steam's steamclient.dll is %s",
            GetModuleHandleA("steamclient.dll") ? "still loaded" : "gone");
        *reinterpret_cast<volatile int*>(0x10) = 1;
    }

    bool g_loadAhead = true;   // lab: "farahead off" to compare
    bool g_labOldRoom = false;   // lab: the limit as before 2026-12-22, and nothing unloaded to make room

    // The models nothing uses, a part every frame until all are gone: all at once stopped the game for up to 0.46 s.
    // True: there is more to do
    bool TidyModels(unsigned freeMb)
    {
        static unsigned s_parts = 0, s_freeMb = 0;
        static double s_total = 0, s_longest = 0, s_rest = 0;
        static std::string s_longestWas;
        if (!s_parts)
        {
            s_total = s_longest = s_rest = 0;
            s_freeMb = freeMb;
        }
        game::ModelPart p = game::FreeModelsPart(3.0 + s_parts / 20);   // longer in time, so that it always ends
        ++s_parts;
        s_total += p.ms;
        s_rest = (std::max)(s_rest, p.ms - p.jobMs);
        if (p.ms > s_longest)
        {
            s_longest = p.ms;
            s_longestWas = p.what;
        }
        if (p.more)
            return true;
        LOG_INFO("Far areas: %s the models nothing uses in %.0f ms (%u MB free before it): %u parts, the longest %.1f ms "
            "(%s; getting ready and tidying up %.1f at most)", p.done ? "unloaded" : "couldn't unload", s_total, s_freeMb,
            s_parts, s_longest, s_longestWas.c_str(), s_rest);
        s_parts = 0;
        return false;
    }

    // Unloads what our game keeps loaded only in case it's needed again, a few ms at a time and once for each look at the
    // memory: kept cells, then the models nothing uses, then the textures. True: all of it was gone through
    bool TidyMemory(const coop::FarMemory& m, unsigned& cellsFreed, bool& moreModels)
    {
        static int s_step = 0;   // 0 cells, 1 models, 2 textures
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        auto ms = [&] {
            QueryPerformanceCounter(&b);
            return (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
        };
        if (s_step == 0)
        {
            unsigned freed = 0;
            while (ms() < 4 && game::FreeUnusedCell())
                ++freed;
            cellsFreed += freed;
            if (freed)
                LOG_INFO("Far areas: unloaded %u cells our game kept in %.0f ms (%u so far; %u MB free before it)", freed,
                    ms(), cellsFreed, m.freeMb);
            else
                s_step = 1;
            if (freed)
                return false;
        }
        const bool textures = s_step == 2;
        s_step = textures ? 0 : 2;
        if (!textures)
        {
            moreModels = TidyModels(m.freeMb);
            return false;
        }
        bool done = game::FreeUnused(game::Unused::Textures);
        LOG_INFO("Far areas: %s the textures nothing uses in %.0f ms (%u MB free before it)", done ? "unloaded" :
            "couldn't unload", ms(), m.freeMb);
        return true;
    }

    // Our game is getting short of memory, or already so short that a far area a friend needs was refused
    void NoteFarMemory(bool refused, const coop::FarMemory& m, uint32_t now)
    {
        static uint32_t s_since = 0, s_looks = 0, s_nextNote = 0, s_nextTidy = 0;
        static unsigned s_freed = 0;
        static coop::FarMemory s_start;
        static coop::RefusedSpell s_spell;
        coop::RefusedSpell::Say say = s_spell.Look(refused, now);
        if (say == coop::RefusedSpell::Say::Off)
        {
            s_since = now;
            s_freed = 0;
            s_start = m;
            s_nextNote = now + 30000;
            s_nextTidy = 0;
            LOG_WARN("Far areas: our game has %u MB of address space free (largest block %u MB, %u MB more set aside for "
                "itself): nothing more is run for friends until there is room", m.freeMb, m.largestMb, m.reservedMb);
        }
        else if (say == coop::RefusedSpell::Say::OnAgain)
        {
            LOG_INFO("Far areas: run for friends again after %.1f s off, or no longer needed (%u MB free, "
                "%u before; largest block %u MB; %u unused cells unloaded)", s_spell.LastedMs() / 1000.0, m.freeMb, s_start.freeMb, m.largestMb, s_freed);
        }
        static bool s_moreModels = false;
        if (s_moreModels)
        {
            if (!game::InMenu())
                s_moreModels = TidyModels(m.freeMb);
        }
        else if ((refused || (m.known && m.freeMb < coop::kFarTidyFreeMb)) && m.looks != s_looks && coop::IsDue(now, s_nextTidy) &&
            !game::InMenu() && !g_labOldRoom)
        {
            s_looks = m.looks;
            if (TidyMemory(m, s_freed, s_moreModels))
                s_nextTidy = now + (refused ? 15000 : 60000);
        }
        if (refused && coop::IsDue(now, s_nextNote))
        {
            s_nextNote = now + 30000;
            LOG_WARN("Far areas: still nothing more run for friends after %.0f s (%u MB free, largest block %u MB, %u "
                "unused cells unloaded)", (now - s_since) / 1000.0, m.freeMb, m.largestMb, s_freed);
        }
    }

    // Another outdoor world (Freeside, the Strip) needs more room to start than far cells do: a friend there can stand
    // among NPCs that are held still while everything else still runs
    void NoteOtherWorldMemory(bool refused, const coop::FarMemory& m, uint32_t now)
    {
        static coop::RefusedSpell s_spell;
        coop::RefusedSpell::Say say = s_spell.Look(refused, now);
        if (say == coop::RefusedSpell::Say::Off)
            LOG_WARN("Second world: a friend is in another outdoor world, and our game is too short of memory to run it "
                "(%u MB free, %u needed to start): NPCs near them are held still until there is room", m.freeMb,
                coop::kFarTidyFreeMb);
        else if (say == coop::RefusedSpell::Say::OnAgain)
            LOG_INFO("Second world: run again after %.1f s off, or no longer needed (%u MB free)", s_spell.LastedMs() / 1000.0,
                m.freeMb);
    }

#ifdef NVCOOP_LAB
    // Test runner: one game's view of shared state, to compare with the other game's. Each item is separated by
    // " ; ". NPCs are keyed by the host's reference (a friend's copies map back to it).
    std::string LabState(const char* what)
    {
        std::string out;
        char one[600];
        if (_stricmp(what, "npcs") == 0)
        {
            std::vector<TESObjectREFR*> actors;
            game::NearbyActors(actors);
            coop::Pose me{};
            game::GetPose(game::Player(), me);
            const float showDistance = game::LoadedReach() - 192;   // as far as NPCs are copied (npcs.cpp)
            // this player first: the runner compares only the host's NPCs within a friend's view
            std::snprintf(one, sizeof(one), "me %08X pos=%.0f,%.0f,%.0f space=%08X reach=%.0f",
                game::RefId(game::Player()), me.x, me.y, me.z, me.space, showDistance);
            out = one;
            for (TESObjectREFR* a : actors)
            {
                if (!a || a == game::Player() || g_standIns.IsStandIn(a))
                    continue;
                uint32_t local = game::RefId(a);
                uint32_t host = g_coop.GetRole() == coop::Role::Friend ? g_npcs.HostRefOf(local) : local;
                if (!host)
                    continue;   // made in this game alone
                dev::LabNpcRow row = dev::LabRowFor(g_coop.GetRole() == coop::Role::Friend &&
                    g_npcs.SwitchedOffForCopy(local), g_npcs.OurRefOf(host) != nullptr);
                if (row == dev::LabNpcRow::Skip)
                    continue;
                if (row == dev::LabNpcRow::NotThere)
                {
                    std::snprintf(one, sizeof(one), " ; npc %08X local=%08X there=0", host, local);
                    out += one;
                    continue;
                }
                coop::Pose at{};
                game::GetPose(a, at);
                const char* name = game::Name(a);
                game::BaseInfo b = game::DescribeBase(a);
                std::snprintf(one, sizeof(one), " ; npc %08X local=%08X base=%08X lbase=%08X lactor=%08X tmpl=%08X "
                    "name=\"%s\" factions=%s pos=%.0f,%.0f,%.0f space=%08X health=%.0f dead=%d anim=%d shown=%d "
                    "destroyed=%d on=%d",
                    host, local, b.base, b.leveledBase, b.leveledActor,
                    game::LabTemplate(a), name ? name : "", game::LabFactions(a).c_str(), at.x, at.y, at.z, at.space,
                    game::Health(a), game::IsDead(a) ? 1 : 0, game::AnimAction(a),
                    at.space == me.space && std::hypot(at.x - me.x, at.y - me.y) <= showDistance ? 1 : 0,
                    game::IsDestroyed(a) ? 1 : 0, game::IsEnabled(a) ? 1 : 0);
                out += one;
            }
            return out;
        }
        if (_stricmp(what, "rep") == 0)
        {
            std::snprintf(one, sizeof(one), "karma %d ; progress me xp=%d people=%d creatures=%d", game::PlayerKarma(),
                game::PlayerXp(), game::KillCount(game::KillStat::People), game::KillCount(game::KillStat::Creatures));
            out = one;
            for (const auto& r : game::ReadReputations())
            {
                std::snprintf(one, sizeof(one), " ; rep %08X fame=%.0f infamy=%.0f", r.form, r.fame, r.infamy);
                out += one;
            }
            return out;
        }
        if (_strnicmp(what, "quests ", 7) == 0)   // quests <hex id> [<hex id> ...]
        {
            for (const char* p = what + 7; *p;)
            {
                char* end = nullptr;
                unsigned long id = std::strtoul(p, &end, 16);
                if (end == p)
                    break;
                std::snprintf(one, sizeof(one), "%squest %08lX stage=%d", out.empty() ? "" : " ; ", id,
                    game::QuestStage(static_cast<uint32_t>(id)));
                out += one;
                p = end;
            }
            return out.empty() ? "quests <hex id> [<hex id> ...]" : out;
        }
        if (_strnicmp(what, "items ", 6) == 0)   // items <hex base>: how many our player holds, and those near us
        {
            uint32_t base = std::strtoul(what + 6, nullptr, 16);
            std::vector<game::Item> mine;
            int32_t held = 0;
            if (game::Contents(game::Player(), mine))
                for (const auto& item : mine)
                    if (item.id == base)
                        held += item.count;
            std::snprintf(one, sizeof(one), "inv %08X count=%d", base, held);
            out = one;
            std::vector<TESObjectREFR*> found;
            game::ItemsNear(found, game::LoadedReach());
            for (TESObjectREFR* ref : found)
            {
                game::WorldItem w = game::ReadWorldItem(ref);
                if (w.base != base || !game::IsThere(w))
                    continue;
                uint32_t id = game::RefId(ref);
                uint32_t hostRef = g_coop.GetRole() == coop::Role::Friend ? g_coop.HostItemOf(id) : id;
                std::snprintf(one, sizeof(one), " ; world %08X count=%d host=%08X pos=%.0f,%.0f,%.0f dist=%.0f", id,
                    w.count < 1 ? 1 : w.count, hostRef, w.x, w.y, w.z, game::DistanceToPlayer(ref));
                out += one;
            }
            return out;
        }
        if (_stricmp(what, "itemmoves") == 0)   // how many item moves our game sent and carried out, all told
        {
            std::snprintf(one, sizeof(one), "moves sent=%u applied=%u carrying=%08X sank=%u", g_items.MovesSent(),
                g_items.MovesApplied(), game::GrabbedItem(), g_items.Sank());
            return one;
        }
        if (_stricmp(what, "bodyposes") == 0)   // how many body poses our game sent and heard
        {
            std::snprintf(one, sizeof(one), "poses sent=%u heard=%u", g_npcs.Bodies().PosesSent(),
                g_npcs.Bodies().PosesHeard());
            return one;
        }
        if (_strnicmp(what, "body ", 5) == 0)   // body <hex ref>: where some of its bones are, in our game
        {
            TESObjectREFR* ref = game::LookupRef(std::strtoul(what + 5, nullptr, 16));
            if (!ref || !game::IsActor(ref))
                return "no such body here";
            std::snprintf(one, sizeof(one), "body %08X dead=%d carrying=%d", game::RefId(ref), game::IsDead(ref) ? 1 : 0,
                game::GrabbedItem() == game::RefId(ref) ? 1 : 0);
            out = one;
            for (const char* bone : {"Bip01 Pelvis", "Bip01 Spine2", "Bip01 Head", "Bip01 L Hand", "Bip01 R Hand", "Bip01 L Foot",
                     "Bip01 R Foot"})
                if (float at[3]; game::NodeWorldPos(ref, bone, at))
                {
                    std::snprintf(one, sizeof(one), " ; bone %s pos=%.1f,%.1f,%.1f", bone, at[0], at[1], at[2]);
                    out += one;
                }
            return out;
        }
        if (_stricmp(what, "mybody") == 0)   // is our own third-person body there, drawn, and where we stand?
            return game::OwnBody();
        if (_stricmp(what, "boxes") == 0)   // containers near us, nearest first
        {
            std::vector<TESObjectREFR*> boxes;
            game::ContainersNear(boxes, 4096);
            std::sort(boxes.begin(), boxes.end(), [](TESObjectREFR* a, TESObjectREFR* b) {
                return game::DistanceToPlayer(a) < game::DistanceToPlayer(b); });
            for (size_t i = 0; i < boxes.size() && i < 20; ++i)
            {
                game::DoorInfo lock = game::ReadDoor(boxes[i]);
                std::snprintf(one, sizeof(one), "%sbox %08X dist=%.0f locked=%d", out.empty() ? "" : " ; ",
                    game::RefId(boxes[i]), game::DistanceToPlayer(boxes[i]), lock.locked ? 1 : 0);
                out += one;
            }
            return out.empty() ? "none" : out;
        }
        if (_strnicmp(what, "held ", 5) == 0)   // held <hex ref>: the weapon an NPC or a body has on
        {
            TESObjectREFR* who = game::LookupRef(std::strtoul(what + 5, nullptr, 16));
            if (!who || !game::IsActor(who))
                return "no such NPC here";
            std::snprintf(one, sizeof(one), "held %08X%s", game::HeldWeaponId(who),
                game::HoldsHarmless(who) ? " (ours)" : "");
            return one;
        }
        if (_strnicmp(what, "weaponnodes ", 12) == 0)   // weaponnodes <hex ref>: where the weapon's model is on a body
        {
            std::string nodes = game::WeaponNodes(game::LookupRef(std::strtoul(what + 12, nullptr, 16)));
            return nodes.empty() ? "none" : nodes;
        }
        if (_strnicmp(what, "box ", 4) == 0)   // box <hex ref>: a container's items
        {
            TESObjectREFR* box = game::LookupRef(std::strtoul(what + 4, nullptr, 16));
            std::vector<game::Item> items;
            if (!box || !game::Contents(box, items))
                return "no such container here";
            std::sort(items.begin(), items.end(), [](const game::Item& a, const game::Item& b) { return a.id < b.id; });
            for (const auto& item : items)
            {
                std::snprintf(one, sizeof(one), "%sitem %08X x%d", out.empty() ? "" : " ; ", item.id, item.count);
                out += one;
                if (item.health != net::kNoCondition)
                    out += " at=" + std::to_string(item.health);
            }
            return out.empty() ? "empty" : out;
        }
        if (_stricmp(what, "world2") == 0)
            return game::SecondWorldText();
        if (_stricmp(what, "grid") == 0)
            return game::GridState();
        if (_stricmp(what, "held") == 0)   // NPCs near our player that we hold still, and the host's last answer
        {
            for (const game::Npcs::HeldRow& h : g_npcs.HeldNow())
            {
                TESObjectREFR* ref = game::LookupRef(h.ref);
                std::snprintf(one, sizeof(one), "%sheld %08X name=\"%s\" dist=%.0f hidden=%d answer=\"%s\"",
                    out.empty() ? "" : " ; ", h.ref, ref ? game::Name(ref) : "", ref ? game::DistanceToPlayer(ref) : -1.0f,
                    h.hidden ? 1 : 0, h.answer.c_str());
                out += one;
            }
            return out.empty() ? "none" : out;
        }
        if (_stricmp(what, "standins") == 0)   // the friends' characters in our game
        {
            for (const auto& [id, remote] : g_coop.Remotes())
                if (TESObjectREFR* who = g_standIns.Character(id))
                {
                    // where it is, and where its player last said they are (read together, so they can be compared)
                    coop::Pose at{}, want{};
                    game::GetPose(who, at);
                    remote.motion.Newest(want);
                    std::snprintf(one, sizeof(one), "%sstandin %u ref=%08X downed=%d health=%.0f head=%.0f action=%d "
                        "out=%d pos=%.0f,%.0f,%.0f space=%08X want=%.0f,%.0f,%.0f wantspace=%08X",
                        out.empty() ? "" : " ; ", static_cast<unsigned>(id), game::RefId(who),
                        remote.Downed() ? 1 : 0, remote.health, game::LabHeadHeight(who), game::AnimAction(who),
                        (game::StanceFlags(who) & coop::Pose::kWeaponOut) ? 1 : 0, at.x, at.y, at.z, at.space,
                        want.x, want.y, want.z, want.space);
                    out += one;
                    std::snprintf(one, sizeof(one), " pos=%.0f,%.0f,%.0f space=%08X want=%.0f,%.0f,%.0f wantspace=%08X",
                        at.x, at.y, at.z, at.space, want.x, want.y, want.z, want.space);
                    out += one;
                    out += " playing=\"" + game::LabPlaying(who) + "\"";
                }
            return out.empty() ? "none" : out;
        }
        if (_stricmp(what, "self") == 0)   // our own player: downed, game over, how high its head is
        {
            TESObjectREFR* me = game::Player();
            std::snprintf(one, sizeof(one), "self 0 downed=%d over=%d locked=%d health=%.0f head=%.0f action=%d",
                g_downed ? 1 : 0, g_gameOver ? 1 : 0, game::PlayerDisabledControls(), game::Health(me),
                game::LabHeadHeight(me), game::AnimAction(me));
            return one + std::string(" playing=\"") + game::LabPlaying(me) + "\"";
        }
        if (_stricmp(what, "screen") == 0)   // the screen effects active, and the weather
            return game::LabScreen();
        if (_stricmp(what, "locks") == 0)   // doors, boxes and terminals near our player, and their locks
        {
            std::vector<TESObjectREFR*> doors, boxes, terminals;
            game::DoorsNear(doors, game::LoadedReach());
            game::ContainersNear(boxes, game::LoadedReach());
            game::TerminalsNear(terminals, game::LoadedReach());
            auto add = [&](TESObjectREFR* ref, const char* kind) {
                game::DoorInfo d = game::ReadDoor(ref);
                if (!d.open || (game::RefId(ref) >> 24) == 0xFF)
                    return;
                std::snprintf(one, sizeof(one), "%slock %08X kind=%s locked=%d tier=%d open=%d key=%d away=%d "
                    "destroyed=%d dist=%.0f", out.empty() ? "" : " ; ", game::RefId(ref), kind, game::GameSaysLocked(ref),
                    game::LockTier(ref), d.open == 1 || d.open == 2 ? 1 : 0, game::LockNamesKey(ref) ? 1 : 0,
                    d.leadsAway ? 1 : 0, game::IsDestroyed(ref) ? 1 : 0, game::DistanceToPlayer(ref));
                out += one;
            };
            for (TESObjectREFR* r : doors)
                add(r, "door");
            for (TESObjectREFR* r : boxes)
                add(r, "box");
            for (TESObjectREFR* r : terminals)
                add(r, "terminal");
            return out.empty() ? "none" : out;
        }
        if (_stricmp(what, "scene") == 0)   // the scene's portal graph and lights against our cell (far interiors)
            return game::SceneText();
        if (_stricmp(what, "questscripts") == 0)   // scripts near our player that name a quest the host runs
        {
            std::vector<std::string> order = game::LoadOrder();
            for (const auto& q : game::LabQuestScripts([&](uint32_t quest) {
                    return coop::HostRunsQuestsOf(quest, order, g_coop.QuestMods()) &&
                        !coop::IsPerPlayerQuest(quest, order);
                }))
            {
                std::snprintf(one, sizeof(one), "%sqs %08X:%08X:%08X source=%08X script=%08X quest=%08X stage=%d "
                    "next=%d", out.empty() ? "" : " ; ", q.source, q.script, q.quest, q.source, q.script, q.quest,
                    q.stage, q.next);
                out += one;
            }
            return out.empty() ? "none" : out;
        }
        return "labstate npcs | rep | quests <hex ids> | held | box <hex ref> | locks | questscripts | scene | "
            "standins | self | screen";
    }

    // labwalk: our player walks through these points on its own legs, forward key held, so it climbs real stairs
    std::vector<std::pair<float, float>> g_labRoute;
    size_t g_labRouteAt = 0;

    void LabWalkFrame()
    {
        constexpr float kThere = 45;
        constexpr uint8_t kForwardKey = 0x11;   // DIK_W
        coop::Pose me;
        if (g_labRoute.empty() || g_labRouteAt >= g_labRoute.size() || !g_worldLoaded ||
            !game::GetPose(game::Player(), me))
            return;
        while (g_labRouteAt < g_labRoute.size() && std::hypot(g_labRoute[g_labRouteAt].first - me.x,
                g_labRoute[g_labRouteAt].second - me.y) < kThere)
            ++g_labRouteAt;
        bool walking = g_labRouteAt < g_labRoute.size();
        if (walking)
            game::Turn(game::Player(), std::atan2(g_labRoute[g_labRouteAt].first - me.x,
                g_labRoute[g_labRouteAt].second - me.y));
        dev::HoldKey(kForwardKey, walking);
    }

    std::string LabWalk(const char* points)
    {
        if (*points)   // labwalk <x>,<y> [<x>,<y> ...], or labwalk stop
        {
            g_labRoute.clear();
            g_labRouteAt = 0;
            dev::HoldKey(0x11, false);
            float x, y;
            int used = 0;
            while (sscanf_s(points, " %f,%f%n", &x, &y, &used) == 2)
            {
                g_labRoute.push_back({x, y});
                points += used;
            }
        }
        coop::Pose me{};
        game::GetPose(game::Player(), me);
        char out[120];
        std::snprintf(out, sizeof(out), "%s %zu of %zu pos=%.0f,%.0f,%.0f",
            g_labRouteAt < g_labRoute.size() ? "walking" : "arrived", g_labRouteAt, g_labRoute.size(), me.x, me.y, me.z);
        return out;
    }
#endif

#ifdef NVCOOP_LAB
    int g_labScriptMs = 0;

    // Tests: how long frames took since "framecost reset", in steps of 0.1 ms (menus and loading screens left out)
    struct LabFrameTimes { bool on = false; uint32_t frames = 0; double sumMs = 0, longestMs = 0; uint32_t steps[2000] = {}; } g_labFrames;

    std::string LabFrames()
    {
        auto& f = g_labFrames;
        auto part = [&f](double share)
        {
            uint32_t want = static_cast<uint32_t>(f.frames * share), seen = 0;
            for (int i = 0; i < 2000; ++i)
                if ((seen += f.steps[i]) > want)
                    return i / 10.0;
            return 200.0;
        };
        char all[200];
        std::snprintf(all, sizeof(all), "frames=%u avg=%.2f median=%.1f p95=%.1f p99=%.1f p99.9=%.1f longest=%.1f", f.frames,
            f.frames ? f.sumMs / f.frames : 0.0, part(0.5), part(0.95), part(0.99), part(0.999), f.longestMs);
        return all;
    }

#endif

    std::string RunLabLine(std::string line)
    {
        while (!line.empty() && line.back() == ' ')
            line.pop_back();
        while (!line.empty() && line.front() == ' ')
            line.erase(line.begin());
        LOG_INFO("Lab: %s", _strnicmp(line.c_str(), "typeaddress ", 12) == 0 ? "typeaddress (hidden)" : line.c_str());
        if (line.empty())
            return "empty line";
        if (_stricmp(line.c_str(), "status") == 0)
            return LabStatus();
#ifdef NVCOOP_LAB
        if (_strnicmp(line.c_str(), "labstate ", 9) == 0)
            return g_worldLoaded ? LabState(line.c_str() + 9) : "no world loaded";
        if (line == "labwalk" || line.compare(0, 8, "labwalk ") == 0)
            return g_worldLoaded ? LabWalk(line.c_str() + 7) : "no world loaded";
        if (line == "grouptravel on" || line == "grouptravel off")   // tests: place players apart
        {
            g_coop.SetGroupTravel(line == "grouptravel on");
            return line == "grouptravel on" ? "group travel on" : "group travel off";
        }
        if (line.compare(0, 7, "labcut ") == 0)   // labcut <hex ref> <limb>: kill it with that limb off, in our game only
        {
            char* rest = nullptr;
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 7, &rest, 16));
            unsigned long limb = std::strtoul(rest, nullptr, 10);
            if (!ref || !game::IsActor(ref) || limb >= 15)
                return "no such actor or limb";
            game::Kill(ref, static_cast<uint16_t>(1u << limb));
            char mask[32];
            std::snprintf(mask, sizeof(mask), "limbs gone %04X", game::GoneLimbsMask(ref));
            return mask;
        }
        if (line.compare(0, 8, "labmark ") == 0)   // labmark <ms>: press the mark key that long from now
        {
            LabMark(std::strtoul(line.c_str() + 8, nullptr, 10));
            return "will press";
        }
        if (line.compare(0, 9, "labvideo ") == 0)   // labvideo on | off | leastfree <GB> | state
            return LabVideo(line.substr(9));
        if (line == "labmarks")
            return LabMarks();
        if (line.compare(0, 8, "labnote ") == 0)
        {
            uint16_t mark = MarkToNote();
            NoteMark(line.substr(8));
            return "note for " + std::to_string(mark);
        }
        if (line == "farareas on" || line == "farareas off")   // tests: the host's Areas Around Far Friends
        {
            g_config.farAreas = line == "farareas on";
            return g_config.farAreas ? "far areas on" : "far areas off";
        }
        if (line == "celllists")   // tests: freed objects the cells here still list
            return game::LabCellLists();
        if (line == "freedforms")   // tests: does the save guard know a freed form with this heap?
            return game::LabFreedForms();
        if (line == "gatemessage")   // the text of the message box that is open
            return "message " + game::MessageText();
        if (line == "messageopen")   // a box may have buttons and no text
            return game::LabMessageOpen() ? "open" : "no box";
        if (line.compare(0, 13, "messagepress ") == 0)
            return game::LabPressMessage(std::atoi(line.c_str() + 13)) ? "pressed" : "no such button";
        if (line == "gate")   // tests: the scenes that take everyone
            return game::LabGate(g_coop);
        if (line.compare(0, 11, "gatebutton ") == 0)
            return game::LabGateButton(std::atoi(line.c_str() + 11));
        if (line == "physicsguard on" || line == "physicsguard off")   // tests: who writes to memory Havok has freed
            return "physicsguard " + game::HoldFreedPhysics(line == "physicsguard on");
        if (line == "planewatch" || line == "planewatch unlist")   // tests: occlusion planes freed while the scene lists them
            return "planewatch " + game::WatchPlanes(line == "planewatch unlist");
        if (line == "intbuffer on" || line == "intbuffer off")   // tests: far_interior.cpp, off as before 2026-12-23
            return game::LabInteriorBuffer(line == "intbuffer on"), line;
        if (line.rfind("floorhold ", 0) == 0)   // tests: dev/floor_watch.h, ms
            return dev::HoldFloors(std::strtoul(line.c_str() + 10, nullptr, 10)), line;
        if (line == "floors on" || line == "floors off")   // tests: dev/floor_watch.h
            dev::WatchFloors(line == "floors on");
        if (line.rfind("floors", 0) == 0)
            return dev::FloorsText();
        if (line == "halfloaded")
            return dev::HalfLoadedText();
        if (line == "loadlevel on" || line == "loadlevel off")   // tests: load_level.cpp, off as the game does it
            game::LabLoadLevel(line == "loadlevel on");
        if (line.compare(0, 9, "loadlevel") == 0)
            return game::LabLoadLevels();
        if (line == "heapguard")
            return "heapguard" + game::FreedHeapText();
        if (line.compare(0, 10, "heapguard ") == 0)   // tests: who still uses memory the game has freed
            return "heapguard " + game::HoldFreedHeap(line.substr(10));
        if (line == "sweepcheck on" || line == "sweepcheck off")   // tests: which call leaves a physics world's lists wrong
            return "sweepcheck " + game::WatchSweeps(line == "sweepcheck on");
        if (line == "secondworld on" || line == "secondworld off")   // tests: SecondOutdoorArea (on: every world)
        {
            g_config.secondWorld = line == "secondworld on" ? 3 : 0;
            return line;
        }
        if (line == "scenekeep on" || line == "scenekeep off")   // tests: off attaches far cells as before 2026-12-21
        {
            game::KeepSceneGraph(line == "scenekeep on");
            return game::KeepingSceneGraph() ? "scene graph kept" : "scene graph left to the game";
        }
        if (line == "scriptguard on" || line == "scriptguard off")   // tests: script_guard.cpp, off as the game does it
        {
            game::LabLoadedScriptsGuard(line == "scriptguard on");
            return game::LabLoadedScripts();
        }
        if (line == "scriptguard")
            return game::LabLoadedScripts();
        if (line == "cellwait on" || line == "cellwait off")   // tests: cell_wait.cpp, off as the game does it
        {
            game::LabCellWait(line == "cellwait on");
            return game::LabCellWaits();
        }
        if (line == "cellloads on" || line == "cellloads off" || line == "cellloads on meet" || line == "cellloads off meet" ||
            line == "cellloads on meet stall")
        {   // tests: cell_wait.cpp, off: a far cell attached while the loading thread builds one, as before
            game::LabCellLoads(line.compare(10, 2, "on") == 0, line.find(" meet") != std::string::npos,
                line.find(" stall") != std::string::npos);
            return game::LabCellLoadsText();
        }
        if (line == "cellloads")
            return game::LabCellLoadsText();
        if (line == "cellwait")
            return game::LabCellWaits();
        if (line == "cancelhold on" || line == "cancelhold off")   // tests: task_cancel.cpp, off as the game does it
        {
            game::LabCancelHold(line == "cancelhold on");
            return game::LabCancels();
        }
        if (line == "cancellate on" || line == "cancellate off")   // tests: cancel distant land's loads once they have begun
        {
            game::LabCancelLate(line == "cancellate on");
            return game::LabCancels();
        }
        if (line == "waterwatch on" || line == "waterwatch off")   // tests: water_list.cpp
        {
            game::LabWaterWatch(line == "waterwatch on");
            return game::LabWater();
        }
        if (line == "waterlock on" || line == "waterlock off")
        {
            game::LabWaterLock(line == "waterlock on");
            return game::LabWater();
        }
        if (line == "waterguard")
            return game::LabWaterGuard();
        if (line == "water")
            return game::LabWater();
        if (line == "taskwatch on" || line == "taskwatch off")   // tests: task_watch.cpp
        {
            game::LabTaskWatch(line == "taskwatch on");
            return game::LabTasks();
        }
        if (line == "childfix on" || line == "childfix off")   // tests: child_finished.cpp, off as the game does it
        {
            game::LabChildFinished(line == "childfix on");
            return game::LabChildren();
        }
        if (line.rfind("childslow ", 0) == 0)
        {
            game::LabChildSlow(std::atoi(line.c_str() + 10));
            return game::LabChildren();
        }
        if (line == "ownshots on" || line == "ownshots off")   // tests: shot_world.cpp, off as the game does it
        {
            game::LabOwnShots(line == "ownshots on");
            return game::LabShots();
        }
        if (line == "ownshots")
            return game::LabShots();
        if (line == "regionguard on" || line == "regionguard off")   // tests: region_guard.cpp, off as the game does it
            game::LabRegionGuard(line == "regionguard on");
        if (line.rfind("regionguard", 0) == 0)
            return game::LabRegions();
        if (line == "regionnocell")
            return game::LabRegionWithoutCell();
        if (line == "groupguard on" || line == "groupguard off")   // tests: combat_group_guard.cpp, off as the game does it
            game::LabCombatGroupGuard(line == "groupguard on");
        if (line == "groupguard empty")
            return game::LabEmptyCombatGroup();
        if (line == "groupguard gone")   // the next NPC loaded with a fight finds its group gone
            game::LabCombatGroupGone();
        if (line == "groupguard end")   // the next fight that ends finds its group gone
            game::LabCombatGroupGoneAtEnd();
        if (line == "groupguard target")   // one NPC's fight is to lose a target, and finds its group gone
            return game::LabCombatGroupGoneForTarget();
        if (line.rfind("groupguard", 0) == 0)
            return game::LabCombatGroups();
        if (line == "walkguard on" || line == "walkguard off")   // tests: walk_guard.cpp, off as the game does it
            game::LabWalkGuard(line == "walkguard on");
        if (line.rfind("walkguard", 0) == 0)
            return game::LabWalks();
        if (line.rfind("walk ", 0) == 0 && g_worldLoaded)   // where an NPC is on its path
        {
            TESObjectREFR* npc = game::LookupRef(std::strtoul(line.c_str() + 5, nullptr, 16));
            return npc ? game::WalkText(npc) : "no such reference here";
        }
        if (line.rfind("emptywalk ", 0) == 0 && g_worldLoaded)   // a walking NPC loses what walks it
        {
            TESObjectREFR* npc = game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16));
            return npc && game::LabEmptyWalk(npc) ? "emptied" : "not done";
        }
        if (line == "lightqueue on" || line == "lightqueue off")   // tests: light_queue_guard.cpp, off as the game does it
            game::LabLightQueueGuard(line == "lightqueue on");
        if (line == "lightqueue clash" || line == "lightqueue calm")   // the physics step's order of locks, all the time
            game::LabLightQueueClash(line == "lightqueue clash");
        if (line.rfind("lightqueue", 0) == 0)
            return game::LabLightQueue();
        if (line == "celllock on" || line == "celllock off")   // tests: attach_lock.cpp, off as the game and JIP do it
            game::LabAttachCellLock(line == "celllock on");
        if (line.rfind("celllock", 0) == 0)
            return game::LabAttachCellLock() + "; " + game::LabCellLocks();
        if (line == "followerguard on" || line == "followerguard off")   // tests: follower_guard.cpp and ForgetFollowers
        {
            game::LabFollowerGuard(line == "followerguard on");
            game::LabFollowerLists(line == "followerguard on");
        }
        if (line.rfind("followerguard", 0) == 0)
            return game::LabFollowers();
        if (line.rfind("lostfollower ", 0) == 0)
        {
            char* rest = nullptr;
            TESObjectREFR* leader = game::LookupRef(std::strtoul(line.c_str() + 13, &rest, 16));
            TESObjectREFR* next = game::LookupRef(std::strtoul(rest, &rest, 16));
            return game::LabLostFollower(leader, next, *rest ? rest + 1 : "off");
        }
        if (line == "listguard on" || line == "listguard off")   // tests: FreedButListed in game.cpp
            game::LabListGuard(line == "listguard on");
        if (line.rfind("listguard", 0) == 0)
            return game::LabListed();
        if (line == "freeditem")
            return game::LabFreedItem();
        if (line == "emptymove on" || line == "emptymove off")   // tests: MovesItselfByMistake in commands.cpp
        {
            game::LabEmptyMoveGuard(line == "emptymove on");
            return line;
        }
        if (line.rfind("freeduser", 0) == 0)   // tests: ForgetFreedUser in commands.cpp, off as the game does it
            return game::LabFreedUser(line.size() > 10 ? line.substr(10) : "");
        if (line == "helmetguard on" || line == "helmetguard off")   // tests: helmet_guard.cpp, off as the game does it
            game::LabHelmetGuard(line == "helmetguard on");
        if (line == "helmetguard empty" || line == "helmetguard cancelled" || line == "helmetguard gone")
            game::LabNextHelmet(line.substr(12));
        if (line.rfind("helmetguard", 0) == 0)
            return game::LabHelmets();
        if (line == "weaponguard on" || line == "weaponguard off")   // tests: weapon_guard.cpp, off as the game does it
            game::LabWeaponGuard(line == "weaponguard on");
        if (line.rfind("weaponguard slow ", 0) == 0)   // weaponguard slow <ms> <ref>,<ref>...
        {
            char* refs = nullptr;
            int ms = static_cast<int>(std::strtol(line.c_str() + 17, &refs, 10));
            game::LabWeaponSlow(ms, refs);
        }
        if (line.rfind("weaponguard", 0) == 0)
            return game::LabWeapons();
        if (line == "hidebody on" || line == "hidebody off")   // tests: own_body.cpp
        {
            game::LabHideOwnBody(line == "hidebody on");
            return line;
        }
        if (line == "weaponwish on" || line == "weaponwish off")   // tests: weapon_wish.cpp, off as the game does it
        {
            game::LabWeaponWish(line == "weaponwish on");
            return line;
        }
        if (line == "bodyguard on" || line == "bodyguard off")   // tests: body_guard.cpp, off as the game does it
            game::LabBodyGuard(line == "bodyguard on");
        if (line == "bodyguard busy")
            game::LabLoaderBusy();
        if (line.rfind("bodyguard", 0) == 0)
            return game::LabBodies();
        if (line == "idleguard on" || line == "idleguard off")   // tests: idle_guard.cpp, off as the game does it
            game::LabIdleGuard(line == "idleguard on");
        if (line.rfind("idleguard", 0) == 0)
            return game::LabIdles();
        if (line.rfind("idleslots ", 0) == 0 && g_worldLoaded)
            return game::LabIdleSlots(game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16)));
        if (line.rfind("idleshare ", 0) == 0 && g_worldLoaded)
        {
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16));
            return game::LabShareIdle(ref) ? game::LabIdleSlots(ref) : "not shared";
        }
        if (line.rfind("idleplay ", 0) == 0 && g_worldLoaded)   // tests: idleplay <ref> <idle>, as we give one to a copy
        {
            char* rest = nullptr;
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 9, &rest, 16));
            return game::PlayIdle(ref, std::strtoul(rest, nullptr, 16)) ? game::LabIdleSlots(ref) : "not played";
        }
        if (line == "copyguard on" || line == "copyguard off")   // tests: copy_guard.cpp, off as the game does it
            game::LabCopyGuard(line == "copyguard on");
        if (line.rfind("copyguard", 0) == 0)
            return game::LabCopies();
        if (line == "queueguard on" || line == "queueguard off")   // tests: queue_loop_guard.cpp, off as the game does it
            game::LabQueueGuard(line == "queueguard on");
        if (line.rfind("queueguard", 0) == 0)
            return game::LabQueue();
        if (line == "queuelocked")
            return game::LabQueueLocked(game::Player() ? game::Player()->parentCell : nullptr);
        if (line == "queuecheck")
            return game::LabQueueCheck();
        if (line == "shrinkguard on" || line == "shrinkguard off")   // tests: list_shrink_guard.cpp, off as the game does it
            game::LabShrinkGuard(line == "shrinkguard on");
        if (line.rfind("shrinkguard", 0) == 0)
            return game::LabLists();
        if (line == "doorguards on" || line == "doorguards off")   // tests: door_guards.cpp, off as the game does it
            game::LabDoorGuards(line == "doorguards on");
        if (line.rfind("doorguards", 0) == 0)
            return game::LabDoorGuards();
        if (line.rfind("guarddoor ", 0) == 0)   // guarddoor <door, hex> <NPC, hex>
        {
            char* rest = nullptr;
            TESObjectREFR* door = game::LookupRef(std::strtoul(line.c_str() + 10, &rest, 16));
            return game::LabGuardDoor(door, game::LookupRef(std::strtoul(rest, nullptr, 16)));
        }
        if (line == "listcheck")
            return game::LabListCheck();
        if (line == "addguard on" || line == "addguard off")   // tests: add_loop_guard.cpp, off as the game does it
            game::LabAddGuard(line == "addguard on");
        if (line.rfind("addguard", 0) == 0)
            return game::LabAdds();
        if (line.rfind("addlocked ", 0) == 0)
            return game::LabAddLocked(game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16)));
        if (line == "gearwait on" || line == "gearwait off")   // tests: model_loading.cpp, off as it was before
            game::LabGearWait(line == "gearwait on");
        if (line.rfind("gearwait slow ", 0) == 0)
            game::LabWeaponSlow(std::atoi(line.c_str() + 14));
        if (line.rfind("gearwait", 0) == 0)
            return game::LabGear();
        if (line == "swapguard on" || line == "swapguard off")   // tests: body_swap_guard.cpp, off as the game does it
            game::LabBodySwapGuard(line == "swapguard on");
        if (line.rfind("swapguard slow ", 0) == 0)
            game::LabBodySwapSlow(std::atoi(line.c_str() + 15));
        if (line.rfind("swapguard", 0) == 0)
            return game::LabBodySwaps();
        if (line.rfind("copyrace ", 0) == 0)
            return game::LabCopyRace(std::atoi(line.c_str() + 9));
        if (line == "moveguard on" || line == "moveguard off")   // tests: move_guard.cpp, off as the game does it
            game::LabMoveGuard(line == "moveguard on");
        if (line.rfind("moveguard", 0) == 0)
            return game::LabMoves();
        if (line.rfind("takecontroller ", 0) == 0 && g_worldLoaded)   // tests: an NPC with no body in the physics
            return game::LabTakeController(game::LookupRef(std::strtoul(line.c_str() + 15, nullptr, 16)));
        if (line == "childfix")
            return game::LabChildren();
        if (line == "taskwatch")
            return game::LabTasks();
        if (line == "physwatch on" || line == "physwatch off")   // tests: phys_watch.cpp
        {
            game::LabPhysicsWatch(line == "physwatch on");
            return game::LabPhysics();
        }
        if (line == "physwatch")
            return game::LabPhysics();
        if (line == "raylock on" || line == "raylock off")   // tests: physics_list.cpp, off as the game does it
        {
            game::LabPhysicsListLock(line == "raylock on");
            return game::LabPhysicsList();
        }
        if (line == "searchlock on" || line == "searchlock off")   // tests: the same, only for the searches
        {
            game::LabPhysicsSearchLock(line == "searchlock on");
            return game::LabPhysicsList();
        }
        if (line == "listreader on" || line == "listreader off")   // tests: a thread that reads the list as a search does
        {
            game::LabPhysicsReader(line == "listreader on");
            return game::LabPhysicsList();
        }
        if (line == "raywaits")   // tests: what the waiting costs
            return game::LabPhysicsWaits();
        if (line == "framecost reset")
        {
            g_labFrames = LabFrameTimes();
            g_labFrames.on = true;
            return "counting frames";
        }
        if (line == "framecost")
            return LabFrames();
        if (line == "raylock")
            return game::LabPhysicsList();
        if (line == "cancelhold")
            return game::LabCancels();
        if (line.compare(0, 11, "labscripts ") == 0)   // tests: run a tiny script over and over, this many ms a frame
        {
            g_labScriptMs = std::clamp(std::atoi(line.c_str() + 11), 0, 50);
            return "running scripts for " + std::to_string(g_labScriptMs) + " ms a frame";
        }
        if (line == "oldnpcs on" || line == "oldnpcs off")   // tests: the 2026-12-21 fixes for missing and frozen NPCs off, to show what they fix
        {
            game::Npcs::LabOldWay(line == "oldnpcs on");
            coop::g_gridMargin = line == "oldnpcs on" ? 1 : 0;
            return line;
        }
        if (line.compare(0, 8, "nothere ") == 0)   // tests: an NPC the host's game doesn't have, as an empty levelled roll
        {
            game::Npcs::LabNotHere(std::strtoul(line.c_str() + 8, nullptr, 16));
            return line;
        }
        if (line == "keeponlyhere on" || line == "keeponlyhere off")   // tests: the session of 2026-12-23, NPCs only the friend has
        {
            game::Npcs::LabKeepOnlyHere(line == "keeponlyhere on");
            return line;
        }
        if (line == "leavehidden on" || line == "leavehidden off")   // tests: the session of 2026-12-23, companions left switched off
        {
            game::Npcs::LabLeaveHidden(line == "leavehidden on");
            return line;
        }
        if (line == "copydoors on" || line == "copydoors off")   // tests: copies leave through doors, as before
        {
            game::LabCopyDoors(line == "copydoors on");
            return line + " (" + std::to_string(game::CopyDoorsStopped()) + " stopped)";
        }
        if (line.rfind("copydoors use ", 0) == 0)   // tests: each new copy goes to use this door
        {
            game::Npcs::LabUseDoor(std::strtoul(line.c_str() + 14, nullptr, 16));
            return line;
        }
        if (line == "losecopies on" || line == "losecopies off")   // tests: copies made where our game has nothing loaded
        {
            game::Npcs::LabLoseCopies(line == "losecopies on");
            return line;
        }
        if (line == "labmem")   // tests: where our address space goes
            return dev::MemoryText();
        if (line == "labcounts")   // tests: what it is made of
            return dev::CountsText();
        if (line == "labowners")   // tests: and who holds it
            return dev::OwnersText();
        if (line == "labheap on")
            return dev::WatchHeaps();
        if (line == "labheap")
            return dev::HeapsText();
        if (line == "labbalance on" || line == "labbalance off")   // tests: the balance alone, whatever the settings say
            return game::ApplyBalance(line == "labbalance on" ? &coop::CoopBalance() : nullptr) ? "done" : "no player yet";
        if (line.compare(0, 9, "labstock ") == 0)   // tests: what the placed containers of this base in our cell hold
            return game::LabStock(std::strtoul(line.c_str() + 9, nullptr, 16));
        if (line.compare(0, 8, "labfill ") == 0)   // tests: take this much address space, to be near the limit
            return dev::HoldMemory(std::strtoul(line.c_str() + 8, nullptr, 10));
        if (line == "farroom old" || line == "farroom new")   // tests: the memory limit of before 2026-12-22, to show what it cost
        {
            g_labOldRoom = line == "farroom old";
            return line;
        }
        if (line.compare(0, 8, "farwait ") == 0)   // tests: the host's game runs a friend's interior this many ms late
        {
            uint32_t ms = std::strtoul(line.c_str() + 8, nullptr, 10);
            game::LabFarInteriorWait(ms);
            return "farwait " + std::to_string(ms);
        }
        if (line == "farahead on" || line == "farahead off")
        {
            g_loadAhead = line == "farahead on";
            return line;
        }
        if (line == "labqueue")   // tests: what waits to be sent to the other game
        {
            net::SendQueue q = net::LabSendQueue();
            return "queue now=" + std::to_string(q.now) + " most=" + std::to_string(q.most);
        }
        if (line == "labtextures")
            return video_textures::Describe();
        if (line == "labfreecell")   // tests: unload one cell the game keeps
            return game::FreeUnusedCell() ? "unloaded a cell" : "none to unload";
        if (line.compare(0, 9, "labpurge ") == 0)   // tests: the game frees what it keeps but doesn't use
            return dev::Purge(line.substr(9));
        if (line == "bufferfix on" || line == "bufferfix off")   // tests: vertex_buffers.cpp, off as the game does it
        {
            game::LabBufferFix(line == "bufferfix on");
            return game::LabBuffers();
        }
        if (line == "texturetable on" || line == "texturetable off")   // tests: texture_table.cpp, off as the game does it
            game::LabTextureTable(line == "texturetable on");
        if (line.compare(0, 12, "texturetable") == 0)
            return game::LabTextureTableText();
        if (line == "talkend on" || line == "talkend off")   // tests: talk_end.cpp, off as the game does it
            game::LabTalkEnd(line == "talkend on");
        if (line.compare(0, 7, "talkend") == 0)
            return game::LabTalkEnds();
        if (line == "purgeguard on" || line == "purgeguard off")   // tests: purge_guard.cpp, off as the game does it
            game::LabPurgeGuard(line == "purgeguard on");
        if (line.compare(0, 10, "purgeguard") == 0)
            return game::LabPurges();
        if (line == "labpurgeclash")   // tests: a loading screen is drawn while textures are let go; a freeze without the guard
            return game::LabPurgeClash();
        if (line == "labbuffers")
            return game::LabBuffers();
        if (line == "labbufferfail on" || line == "labbufferfail off")   // tests: DirectX refuses to make vertex buffers
            return game::LabBufferFail(line == "labbufferfail on");
        if (line.rfind("ownground", 0) == 0)   // tests: ownground [on|off], ground_guard.cpp
            return game::LabOwnGround(line.size() > 10 ? line.substr(10) : "");
        if (line.rfind("holdup", 0) == 0)   // tests: holdup [on|off|throwonly|nothrow|nomap|edge|<character>], navmesh_guard.cpp
            return game::LabHoldUp(line.size() > 7 ? line.substr(7) : "");
        if (line == "farground on" || line == "farground off")   // tests: the far ground when the physics area moves
            return game::KeepFarGround(line == "farground on") ? "far ground put right" : "far ground left to the game";
        if (line == "fallheight on" || line == "fallheight off")   // tests: the fall height of an NPC put back
            return game::KeepFallHeight(line == "fallheight on") ? "fall height put right" : "fall height left as it is";
        if (line.rfind("falltrace ", 0) == 0)   // tests: falltrace <ref>, or 0 for off
        {
            game::TraceFallOf(std::strtoul(line.c_str() + 10, nullptr, 16));
            return "ok";
        }
        if (line.rfind("landprobe", 0) == 0)   // tests: landprobe [collision layer]
            return game::LabLandProbe(line.size() > 10 ? static_cast<uint32_t>(atoi(line.c_str() + 10)) : 6);
        if (line.rfind("pairs ", 0) == 0)   // tests: pairs <object>: whether the ground can hold its bodies up
            return game::LabPairs(std::strtoul(line.c_str() + 6, nullptr, 16));
        if (line.rfind("jumps ", 0) == 0)   // tests: jumps <character>: who moves it far; jumps 0: what was seen
            return game::LabJumps(std::strtoul(line.c_str() + 6, nullptr, 16));
        if (line == "builtcells on" || line == "builtcells off")   // tests: built_cells.cpp, off as the game does it
        {
            game::LabBuiltCells(line == "builtcells on");
            return "ok";
        }
        if (line == "formids on" || line == "formids off")   // tests: form_ids.cpp, off as the game does it
        {
            game::LabFormIdGuard(line == "formids on");
            return "ok";
        }
        if (line == "formids")
            return game::FormIdGuardText();
        if (line == "planes")   // tests: the occlusion planes the outdoor scene lists
            return game::OcclusionPlanesText();
        if (line == "areawarp on" || line == "areawarp off")   // tests: area_warp.cpp, off as the game does it
        {
            game::LabAreaWarp(line == "areawarp on");
            return "ok";
        }
        if (line == "farforget on" || line == "farforget off")   // tests: a far cell the game unloads
            return game::ForgetUnloadedCells(line == "farforget on") ? "forgotten when unloaded" : "kept as before";
        if (line == "cellbuffer")   // tests: where the grid's cells are in the game's cell buffer
            return game::CellBufferText();
        if (line == "cellbuffer on" || line == "cellbuffer off")   // tests: the grid's cells kept in it
            return game::GuardCellBuffer(line == "cellbuffer on") ? "grid cells kept" : "grid cells as before";
        if (line == "labdevice" || line == "labdevice lose")   // tests: lose the graphics device and get it back
            return dev::LoseDevice(line == "labdevice lose") + "; " + game::LabDeviceBack();
        if (line == "farland on" || line == "farland off")   // tests: load a far cell's land when attaching it
            return game::LoadFarLand(line == "farland on") ? "far land loaded" : "far land left to the game";
        if (line.compare(0, 8, "labkill ") == 0 && g_coop.GetRole() == coop::Role::Friend)
        {
            // a friend's killing shot at the host's NPC <hex ref>: ours dies as our player's kill and the host is
            // told, as a real one does (TakeHits)
            uint32_t hostRef = std::strtoul(line.c_str() + 8, nullptr, 16);
            TESObjectREFR* ours = hostRef ? g_npcs.OurRefOf(hostRef) : nullptr;
            if (!ours || !game::IsActor(ours) || game::IsDead(ours))
                return "no living copy of that NPC here";
            float health = game::Health(ours);
            game::KillByPlayer(ours);
            g_coop.ReportHit(hostRef, health, true);
            char out[64];
            std::snprintf(out, sizeof(out), "killed %08X (host's %08X) for %.0f", game::RefId(ours), hostRef, health);
            return out;
        }
        if (line == "labworn" && g_worldLoaded)   // what our player wears or holds, by slot
        {
            std::string out = "worn";
            char id[12];
            for (uint32_t item : game::PlayerGear())
            {
                std::snprintf(id, sizeof(id), " %08X", item);
                out += id;
            }
            return out;
        }
        if (line.compare(0, 12, "labfindline ") == 0)   // labfindline item|combat|branch|equip [skip]
        {
            char kind[16] = {};
            int skip = 0;
            sscanf_s(line.c_str() + 12, "%15s %d", kind, static_cast<unsigned>(sizeof(kind)), &skip);
            return game::FindLabLine(kind, skip);
        }
        if (line.compare(0, 8, "labline ") == 0)
        {
            // labline <host's NPC, hex> <line, hex> <0 start | 1 end>: our player says the line to that NPC, as if
            // picked in the conversation screen
            unsigned hostRef = 0, info = 0, end = 0;
            if (sscanf_s(line.c_str() + 8, "%x %x %u", &hostRef, &info, &end) != 3)
                return "labline <host's NPC, hex> <line, hex> <0 start | 1 end>";
            TESObjectREFR* speaker = g_coop.GetRole() == coop::Role::Friend ? g_npcs.OurRefOf(hostRef) :
                game::LookupRef(hostRef);
            if (!speaker || !game::IsActor(speaker))
                return "no such NPC here";
            if (!game::Dialogue::LabOwnLine(info, end != 0, speaker))
                return "not said (no such line, or not in a co-op game)";
            char out[96];
            std::snprintf(out, sizeof(out), "said line %08X (%s) to %08X", info, end ? "end" : "start",
                game::RefId(speaker));
            return out;
        }
        if (line.compare(0, 11, "labkeepours") == 0)   // labkeepours <quest, hex>|0: the host's word on it is not taken
        {
            g_quests.LabKeepOurs(std::strtoul(line.c_str() + 11, nullptr, 16));
            return "set";
        }
        if (line == "labtalk")   // the conversation screen: its state, line and options
            return dev::TalkState();
        if (line == "labtalk next")   // the click that skips the line being said
            return dev::TalkNext();
        if (line.compare(0, 13, "labtalk pick ") == 0)   // labtalk pick <line, hex>: clicks that option
            return dev::TalkPick(std::strtoul(line.c_str() + 13, nullptr, 16));
        if (line.compare(0, 7, "labvar ") == 0 && g_worldLoaded)
            return dev::ScriptVariable(line.c_str() + 7);
        if (line.compare(0, 9, "labfight ") == 0)
        {
            // labfight <host's NPC, hex>: whether it would attack each player, by its own game's rules ("me 100 player 1 0")
            uint32_t hostRef = std::strtoul(line.c_str() + 9, nullptr, 16);
            TESObjectREFR* npc = g_coop.GetRole() == coop::Role::Friend ? g_npcs.OurRefOf(hostRef) :
                game::LookupRef(hostRef);
            if (!npc || !game::IsActor(npc) || !g_worldLoaded)
                return "no such NPC here";
            std::string out = "me " + std::to_string(game::WouldAttack(npc, game::Player()));
            for (const auto& other : g_coop.Remotes())
                if (TESObjectREFR* standIn = g_standIns.Character(other.first))
                    out += " player " + std::to_string(other.first) + " " + std::to_string(game::WouldAttack(npc, standIn));
            return out;
        }
        if (line.compare(0, 10, "labattack ") == 0 && g_worldLoaded)
        {
            // labattack <NPC, hex> <whom, hex>: attacks as a pickpocket's victim does, without any theft
            char* rest = nullptr;
            TESObjectREFR* npc = game::LookupRef(std::strtoul(line.c_str() + 10, &rest, 16));
            TESObjectREFR* whom = game::LookupRef(std::strtoul(rest, nullptr, 16));
            if (!npc || !whom)
                return "labattack <NPC, hex> <whom, hex>";
            game::AttackThief(npc, whom);
            return "attacks";
        }
        if (line.compare(0, 10, "labtarget ") == 0)
        {
            // labtarget <host's NPC, hex>: who it fights here: "host", "player <id>" (a stand-in), "me", or a ref
            uint32_t hostRef = std::strtoul(line.c_str() + 10, nullptr, 16);
            TESObjectREFR* npc = g_coop.GetRole() == coop::Role::Friend ? g_npcs.OurRefOf(hostRef) :
                game::LookupRef(hostRef);
            if (!npc || !game::IsActor(npc))
                return "no such NPC here";
            uint32_t target = game::IsDead(npc) ? 0 : game::CombatTarget(npc);
            TESObjectREFR* t = target ? game::LookupRef(target) : nullptr;
            char out[64];
            if (!t)
                return "none";
            if (t == game::Player())
                return g_coop.GetRole() == coop::Role::Host ? "host" : "me";
            if (int id = g_standIns.PlayerIdOf(t); id >= 0)
                std::snprintf(out, sizeof(out), "player %d", id);
            else
                std::snprintf(out, sizeof(out), "%08X", target);
            return out;
        }
        if (_strnicmp(line.c_str(), "labpick ", 8) == 0 || _strnicmp(line.c_str(), "labhack ", 8) == 0)
        {
            // our player picks a lock or hacks a terminal <hex ref> as the screen's success does (no mini-game);
            // a friend's game then tells the host, whose game decides (doors.cpp)
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 8, nullptr, 16));
            return game::LabOpenLock(ref, _strnicmp(line.c_str(), "labhack ", 8) == 0 ? net::LockHow::Hacked :
                net::LockHow::Picked);
        }
        if (_strnicmp(line.c_str(), "labzero ", 8) == 0)   // labzero <ms>: the others are told we have no health that long
        {
            g_labZeroUntil = GetTickCount() + std::min<unsigned long>(std::strtoul(line.c_str() + 8, nullptr, 10), 5000);
            return "told";
        }
        if (_strnicmp(line.c_str(), "labpose ", 8) == 0)   // labpose <hex ref>: it plays the downed animation, down or not
        {
            TESObjectREFR* who = game::LookupRef(std::strtoul(line.c_str() + 8, nullptr, 16));
            if (!who)
                return "labpose <hex ref>";
            game::PlayAnimFile(who, "Characters\\_Male\\IdleAnims\\dlcpittlayingonfloorinpain.kf");
            return "playing";
        }
        if (_strnicmp(line.c_str(), "labkey ", 7) == 0)   // labkey <DIK scan code, hex> <ms>: a key held that long
        {
            char* rest = nullptr;
            unsigned long scan = std::strtoul(line.c_str() + 7, &rest, 16), ms = std::strtoul(rest, nullptr, 10);
            if (!scan || scan > 0xFF || !ms || ms > 10000)
                return "labkey <DIK scan code, hex> <ms>";
            dev::HoldKey(static_cast<uint8_t>(scan), true, ms);
            return "held";
        }
        if (line.compare(0, 8, "lablook ") == 0)   // our player looks at it: lablook <hex ref>
            return game::LabLook(game::LookupRef(std::strtoul(line.c_str() + 8, nullptr, 16))) ? "looking" : "not here";
        if (line == "labaim")   // what our player aims at: the game's crosshair, and a ray of our own
        {
            game::CrosshairPick at;
            TESObjectREFR* aimed = game::CrosshairRef();
            game::CrosshairPoint(at);
            char said[300];
            std::snprintf(said, sizeof(said), "aimed=%08X ray hit=%d ref=%08X on '%s' at %.0f,%.0f,%.0f, %.0f away",
                aimed ? aimed->refID : 0, at.hit, at.ref, at.what, at.at[0], at.at[1], at.at[2], at.distance);
            return said;
        }
        if (line.compare(0, 8, "labgrab ") == 0)   // our player carries an item or a body: labgrab <hex ref>
        {
            uint32_t id = std::strtoul(line.c_str() + 8, nullptr, 16);
            return game::LabGrab(game::LookupRef(id)) ? "carrying" : "not carried";
        }
        if (line == "labletgo")
        {
            game::LetGoOfGrab();
            return "let go";
        }
        if (line.compare(0, 8, "labturn ") == 0)   // our player turns by <degrees>, clockwise
        {
            coop::Pose me{};
            if (!game::GetPose(game::Player(), me))
                return "no player";
            float to = me.heading + std::strtof(line.c_str() + 8, nullptr) / 57.29578f;
            game::Turn(game::Player(), to);
            char said[32];
            std::snprintf(said, sizeof(said), "faces %.1f", to * 57.29578f);
            return said;
        }
        if (line.compare(0, 9, "labshift ") == 0)
        {
            // an item moved in our game alone, as its own physics does: labshift <hex ref> <x> <y> <z>, all relative
            unsigned id = 0;
            float x = 0, y = 0, z = 0;
            TESObjectREFR* ref = sscanf_s(line.c_str() + 9, "%x %f %f %f", &id, &x, &y, &z) == 4 ?
                game::LookupRef(id) : nullptr;
            game::WorldItem w = game::ReadWorldItem(ref);
            if (!game::IsThere(w))
                return "no such item here";
            game::MoveItem(ref, w.x + x, w.y + y, w.z + z, w.rx, w.ry, w.rz);
            return "moved";
        }
        if (_strnicmp(line.c_str(), "labhurt ", 8) == 0)   // labhurt <hex ref> <damage>: our own player's hit
        {
            char* rest = nullptr;
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 8, &rest, 16));
            float damage = static_cast<float>(std::strtod(rest, nullptr));
            if (!ref || !game::IsActor(ref) || !(damage > 0))
                return "labhurt <actor, hex> <damage>";
            game::LabOwnHit(ref, damage);
            return "hurt";
        }
        if (_strnicmp(line.c_str(), "labsenses ", 10) == 0)
        {
            // what an actor knows of each player in our game: how far, whether it sees and has noticed them
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16));
            coop::Pose at, them;
            if (!ref || !game::IsActor(ref) || !game::GetPose(ref, at))
                return "labsenses <actor, hex>";
            std::string out;
            auto add = [&](int id, TESObjectREFR* who)
            {
                if (!who || !game::GetPose(who, them))
                    return;
                char one[160];
                int senses = game::Senses(ref, who);
                std::snprintf(one, sizeof(one), "%splayer %d distance=%.0f los=%d noticed=%d", out.empty() ? "" : " ; ",
                    id, std::hypot(them.x - at.x, them.y - at.y), senses & 1, (senses >> 1) & 1);
                out += one;
            };
            add(g_coop.MyPlayerId(), game::Player());
            for (const auto& [id, remote] : g_coop.Remotes())
                add(id, g_standIns.Character(id));
            return out;
        }
        if (_strnicmp(line.c_str(), "labface ", 8) == 0)
        {
            // an actor turns its body to face another, from where both are in our game: labface <hex ref> <hex target>
            unsigned long id = 0, target = 0;
            TESObjectREFR* ref = sscanf_s(line.c_str() + 8, "%lx %lx", &id, &target) == 2 ? game::LookupRef(id) :
                nullptr;
            TESObjectREFR* to = ref ? game::LookupRef(target) : nullptr;
            if (!ref || !to || !game::IsActor(ref))
                return "labface <actor, hex> <target, hex>";
            return game::LabFace(ref, to);
        }
        if (_strnicmp(line.c_str(), "labrefvars ", 11) == 0)   // labrefvars <hex ref>: its script's variables
            return game::LabRefVars(std::strtoul(line.c_str() + 11, nullptr, 16));
        if (_strnicmp(line.c_str(), "laboff ", 7) == 0)   // laboff <hex ref>: whether it is switched off in our game
        {
            const TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 7, nullptr, 16));
            return !ref ? "no such reference here" : game::IsEnabled(ref) ? "on" : "off";
        }
        if (_strnicmp(line.c_str(), "labdropped ", 11) == 0)   // labdropped <hex ref or item>: our player has just dropped it
            return game::LabStep(std::strtoul(line.c_str() + 11, nullptr, 16), 0x4) ? line : "no script on it here";
        if (_strnicmp(line.c_str(), "labtake ", 8) == 0)   // labtake <hex item>: our player gets and uses one, unsent
            return game::LabTake(std::strtoul(line.c_str() + 8, nullptr, 16)) ? line : "couldn't";
        if (_strnicmp(line.c_str(), "labprogress ", 12) == 0)   // labprogress on|off: what a friend finds counts
        {
            game::LabFriendProgress(_stricmp(line.c_str() + 12, "off") != 0);
            return line;
        }
        if (_strnicmp(line.c_str(), "labdoor ", 8) == 0)
        {
            // a door set open (1) or shut (0) in our game alone, whatever its lock: labdoor <hex ref> <0|1>
            char* rest = nullptr;
            TESObjectREFR* ref = game::LookupRef(std::strtoul(line.c_str() + 8, &rest, 16));
            if (!ref || !game::ReadDoor(ref).open || !rest || (std::strcmp(rest, " 0") && std::strcmp(rest, " 1")))
                return "labdoor <door, hex> <0|1>";
            game::SetDoorOpen(ref, rest[1] == '1');
            return "set";
        }
        if (_strnicmp(line.c_str(), "labquest ", 9) == 0 && g_coop.GetRole() == coop::Role::Friend && g_coop.InGame())
        {
            // a quest command as our game's script <script> running on <source> sends it: labquest <script> <source>
            // <quest> <stage> (hex, but the stage decimal)
            unsigned long script = 0, source = 0, quest = 0, stage = 0;
            if (sscanf_s(line.c_str() + 9, "%lx %lx %lx %lu", &script, &source, &quest, &stage) != 4 || stage > 255)
                return "labquest <script> <source> <quest> <stage>";
            net::QuestCommand c{net::QuestCommandKind::SetStage, static_cast<uint32_t>(quest),
                static_cast<uint32_t>(stage), 0, static_cast<uint32_t>(script), static_cast<uint32_t>(source)};
            g_coop.SendQuestCommand(c);
            return "sent";
        }
        if (line == "role")
            return g_coop.GetRole() == coop::Role::Host ? "host" : g_coop.GetRole() == coop::Role::Friend ?
                (g_coop.InGame() ? "friend joined" : "friend joining") : "off";
#endif
        if (_strnicmp(line.c_str(), "coop fakelag ", 13) == 0)
        {
            std::string args = line.substr(13);
            net::FakeLag lag;
            if (args.find(',') != std::string::npos)
            {
                if (!net::ParseFakeLag(args.c_str(), lag))
                    return "coop fakelag <ping ms>,<jitter ms>,<lost %>: not that";
            }
            else if (_stricmp(args.c_str(), "off") != 0)
            {
                unsigned ping = 0, lost = 0;
                char extra = 0;
                int got = sscanf_s(args.c_str(), "%u %u %c", &ping, &lost, &extra, 1u);
                char text[48];
                std::snprintf(text, sizeof(text), "%u,0,%u", ping, lost);
                if (got < 1 || got > 2 || std::strspn(args.c_str(), "0123456789 ") != args.size() ||
                    !net::ParseFakeLag(text, lag))
                    return "coop fakelag <ping ms> [lost %] (ping up to 10000, lost up to 100), or coop fakelag off";
            }
            g_coop.GetSession().SetFakeLag(lag);
            char said[96];
            std::snprintf(said, sizeof(said), "fake lag: ping %u ms, %u%% lost%s", lag.pingMs, lag.lossPercent,
                lag.On() ? "" : " (off)");
            return said;
        }
        if (line.compare(0, 11, "killcopies ") == 0 && g_coop.GetRole() == coop::Role::Friend)
        {
            int wanted = std::atoi(line.c_str() + 11);
            std::vector<TESObjectREFR*> actors;
            game::NearbyActors(actors);
            coop::Pose me{};
            game::GetPose(game::Player(), me);
            const float showDistance = game::LoadedReach() - 192;   // as far as NPCs are copied (npcs.cpp)
            int killed = 0;
            for (TESObjectREFR* a : actors)
                if (killed < wanted && a != game::Player() && !game::IsDead(a) &&
                    std::strstr(game::Name(a), "Powder Ganger") && g_npcs.HostRefOf(game::RefId(a)))
                {
                    game::Kill(a);
                    ++killed;
                }
            return "killed " + std::to_string(killed) + " copies here";
        }
        if (line.compare(0, 10, "friendhit ") == 0 && g_coop.GetRole() == coop::Role::Friend)
        {
            char* rest = nullptr;
            float damage = static_cast<float>(std::strtod(line.c_str() + 10, &rest));
            while (rest && *rest == ' ')
                ++rest;
            std::string name = rest && *rest ? rest : "Powder Ganger";
            std::vector<TESObjectREFR*> actors;
            game::NearbyActors(actors);
            coop::Pose me{};
            game::GetPose(game::Player(), me);
            const float showDistance = game::LoadedReach() - 192;   // as far as NPCs are copied (npcs.cpp)
            TESObjectREFR* nearest = nullptr;
            for (TESObjectREFR* a : actors)
                if (a != game::Player() && !game::IsDead(a) && std::strstr(game::Name(a), name.c_str()) &&
                    (!nearest || game::DistanceToPlayer(a) < game::DistanceToPlayer(nearest)))
                    nearest = a;
            uint32_t hostRef = nearest ? g_npcs.HostRefOf(game::RefId(nearest)) : 0;
            if (!hostRef)
                return "no " + name + " copy near us";
            g_coop.ReportHit(hostRef, damage);
            char out[64];
            std::snprintf(out, sizeof(out), "hit the host's %08X", hostRef);
            return out;
        }
        if (line.compare(0, 4, "say ") == 0)
        {
            g_labChat.push_back(line.substr(4));
            return "said";
        }
        if (line.size() == 6 && line.compare(0, 5, "mode ") == 0 && line[5] >= '0' && line[5] <= '3')
        {
            if (!g_modeAsked)
                return "no mode question open";
            g_modeAsked = false;
            game::DropQuestion(kModeQuestion);
            PickSwitches(coop::SaveModeFromButton(line[5] - '0'));
            return coop::Describe(g_ourMode);
        }
        if (line == "talk on" || line == "talk off")
        {
            g_labTalking = line == "talk on";
            return g_labTalking ? "talking" : "not talking";
        }
        if (line == "chatbox")
            return game::OpenChat() ? "opened" : "can't open";
        if (line.compare(0, 5, "type ") == 0)
        {
            std::string what = line.substr(5);
            if (what == "enter" || what == "esc")
                game::TypeChat(what == "enter" ? '\r' : 0x1B);
            else
                for (char c : what)
                    game::TypeChat(static_cast<unsigned char>(c));
            return "typed";
        }
        if (line == "modfix yes" || line == "modfix no")
        {
            if (g_coop.GetFriendState() != coop::FriendState::FixingMods)
                return "no mod question open";
            g_modAsked = false;
            game::DropQuestion(kModQuestion);
            g_coop.AnswerModFix(line == "modfix yes");
            StartedFixing();
            return "answered";
        }
        if (line == "rtmfix yes" || line == "rtmfix no")
        {
            if (!g_rtmAsked)
                return "no Real Time Menus question open";
            g_rtmAsked = false;
            game::DropQuestion(kRtmQuestion);
            if (line == "rtmfix yes")
                FixRealTimeMenus();
            else
                LOG_INFO("Main menu: Real Time Menus left as it is (not now)");
            return g_rtmFixed ? "fixed" : "not fixed";
        }
        if (line == "approve yes" || line == "approve no")
        {
            if (!g_openJoinAsk)
                return "nobody is asking";
            game::DropQuestion(kJoinQuestion);
            AnswerJoinAsk(line == "approve yes");
            return "answered";
        }
        if (line == "sit" || _strnicmp(line.c_str(), "sit ", 4) == 0)
        {
            TESObjectREFR* who = line == "sit" ? game::Player() :
                game::LookupRef(static_cast<uint32_t>(std::strtoul(line.c_str() + 4, nullptr, 16)));
            if (!who || !g_worldLoaded)
                return "no such actor";
            TESObjectREFR* chair = game::SitInNearestChair(who);
            char out[96];
            std::snprintf(out, sizeof(out), "furniture %08X %s", chair ? game::RefId(chair) : 0,
                chair ? game::Name(chair) : "(none near)");
            return out;
        }
#ifdef NVCOOP_LAB
        if (line == "talktravel on" || line == "talktravel off")   // tests: EndTalkToTravel, off as before it
        {
            game::LabTalkTravel(line == "talktravel on");
            return line;
        }
        if (line == "inmenu")
            return std::string("menu=") + (game::InMenu() ? "1" : "0") + " talk=" + (game::InDialogue() ? "1" : "0");
#endif
        if (line == "teleporter")
        {
            TESForm* item = game::TeleporterItem();
            if (!item || !g_coop.InGame() || !game::Player())
                return "no teleporter";
            game::ChangeItem(game::Player(), item->refID, -1);
            return "used";
        }
        if (line.size() == 10 && line.compare(0, 9, "teleport ") == 0 && line[9] >= '0' && line[9] <= '9')
        {
            if (!g_teleportAsked)
                return "nothing to pick";
            g_teleportAsked = false;
            game::DropQuestion(kTeleportQuestion);
            size_t choice = static_cast<size_t>(line[9] - '0');
            if (choice >= g_teleportChoices.size())
                return "cancelled";
            auto [who, bring] = g_teleportChoices[choice];
            g_coop.AskTeleport(bring ? who : g_coop.MyPlayerId(), bring ? g_coop.MyPlayerId() : who);
            return std::string(bring ? "bringing " : "going to ") + g_coop.NameOf(who);
        }
        if (_strnicmp(line.c_str(), "typeaddress ", 12) == 0)
        {
            if (!g_typingAddress)
                return "no address box";
            game::TypeIntoEntry(line.substr(12));
            return "typed";
        }
        if (line.size() == 6 && line.compare(0, 5, "pick ") == 0 && line[5] >= '0' && line[5] <= '9' &&
            (g_askedHowToJoin || g_askedHostWho))
        {
            int id = g_askedHowToJoin ? kJoinHowQuestion : kHostWhoQuestion;
            game::DropQuestion(id);
            int choice = line[5] - '0';
            if (id == kHostWhoQuestion)
            {
                g_askedHostWho = false;
                if (choice > 1)
                    return "cancelled";
                HostFor(choice == 1);
                return choice == 1 ? "hosting, by IP too" : "hosting";
            }
            g_askedHowToJoin = false;
            if (choice >= static_cast<int>(g_howChoices.size()))
                return "cancelled";
            switch (g_howChoices[choice])
            {
            case JoinHow::SteamFriend: JoinSteamFriend(); return "Steam friends";
            case JoinHow::TypeAddress: StartAddressEntry(); return "address box";
            case JoinHow::LastAddress:
                JoinHost({0, g_config.joinAddress, "the host by IP", g_config.joinPort});
                return "picked the last IP address";
            case JoinHow::LanCoop:
                JoinHost({0, g_config.address, kLanCoopLabel});
                return std::string("picked ") + kLanCoopLabel;
            }
            return "cancelled";
        }
        if (line.size() == 6 && line.compare(0, 5, "pick ") == 0 && line[5] >= '0' && line[5] <= '9')
        {
            if (!g_askedWhoToJoin)
                return "nothing to pick";
            g_askedWhoToJoin = false;
            game::DropQuestion(kJoinWhoQuestion);
            size_t choice = static_cast<size_t>(line[5] - '0');
            if (choice >= g_joinChoices.size())
                return "cancelled";
            JoinHost(g_joinChoices[choice]);
            return "picked " + g_joinChoices[choice].label;
        }
        if (line == "menu host" || line == "menu join")
        {
            (line == "menu host" ? HostClicked : JoinClicked)();
            return "clicked";
        }
        if (line.compare(0, 17, "companion follow ") == 0 || line.compare(0, 15, "companion wait ") == 0)
        {
            bool follow = line[10] == 'f';
            uint32_t ref = static_cast<uint32_t>(std::strtoul(line.c_str() + (follow ? 17 : 15), nullptr, 10));
            uint8_t leader = 0;
            if (!g_coop.CompanionLeader(ref, leader))
                return "not one of the group's companions";
            g_coop.OrderCompanion(ref, follow ? net::CompanionOrderKind::FollowMe : net::CompanionOrderKind::Wait);
            return "told";
        }
#ifdef NVCOOP_LAB
        if (line.rfind("loadstall ", 0) == 0)   // tests: the next load stands still for this many seconds
        {
            g_labLoadStall = std::atoi(line.c_str() + 10);
            return "the next load stands still for " + std::to_string(g_labLoadStall) + " s";
        }
#endif
        if (line == "crashtest")
        {
            LOG_WARN("Lab: crashing on purpose");
            *reinterpret_cast<volatile int*>(0x10) = 1;
            return "";
        }
#ifdef NVCOOP_LAB
        // Johnny Guitar's own references (crash.cpp): one is gone, or their whole table
        if (line == "crashtest overlay" || line == "crashtest overlaytable")
        {
            auto plugin = reinterpret_cast<uintptr_t>(GetModuleHandleA("johnnyguitar.dll"));
            if (!plugin || *reinterpret_cast<uint32_t*>(plugin + *reinterpret_cast<uint32_t*>(plugin + 0x3C) + 8) != 0x6A1A9B80)
                return "no johnnyguitar.dll, or another version";
            LOG_WARN("Lab: the plugin will crash on purpose");
            DWORD old = 0;
            if (line == "crashtest overlaytable")
                VirtualProtect(reinterpret_cast<void*>(plugin + 0x46724), 32, PAGE_NOACCESS, &old);
            else
            {
                void* gone = VirtualAlloc(nullptr, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
                *reinterpret_cast<uint32_t*>(plugin + 0x46724 + 16) = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(gone));
            }
            return "the plugin will crash";
        }
#endif
#ifdef NVCOOP_LAB
        if (line == "itemids old" || line == "itemids new")   // old: as before the fix, item copies' IDs outlive a load
        {
            game::LabOldItemIds(line == "itemids old");
            return line;
        }
        if (line == "overlayrefs")   // the IDs of Johnny Guitar's own 8 references
        {
            auto plugin = reinterpret_cast<uintptr_t>(GetModuleHandleA("johnnyguitar.dll"));
            if (!plugin || *reinterpret_cast<uint32_t*>(plugin + *reinterpret_cast<uint32_t*>(plugin + 0x3C) + 8) != 0x6A1A9B80)
                return "no johnnyguitar.dll, or another version";
            std::string out = "overlay";
            for (int i = 0; i < 8; ++i)
            {
                auto* ref = reinterpret_cast<TESObjectREFR**>(plugin + 0x46724)[i];
                char one[12];
                snprintf(one, sizeof(one), " %08X", ref ? ref->refID : 0);
                out += one;
            }
            return out;
        }
#endif
        if (line == "crashtest box")   // the game's own "pure virtual function call", on a thread of its own
        {
            HANDLE t = CreateThread(nullptr, 0, [](void*) -> DWORD {
                reinterpret_cast<void(__cdecl*)()>(0x00EC60FA)();
                return 0;
            }, nullptr, 0, nullptr);
            if (t)
                CloseHandle(t);
            return "asked for the game's error box";
        }
        if (line == "crashtest exit")
        {
            std::atexit(CrashAtExit);
            LOG_WARN("Lab: the game will crash as it closes, on purpose");
            return "it will crash as it closes";
        }
        if (line == "crashtest param")
        {
            char tiny[2];
            errno_t error = strcpy_s(tiny, sizeof(tiny), line.c_str());
            return "the runtime said invalid parameter (" + std::to_string(error) + ") and the game went on";
        }
        if (line == "freezetest" || _strnicmp(line.c_str(), "freezetest ", 11) == 0)   // freezetest [seconds]
        {
            int seconds = line.size() > 11 ? std::clamp(std::atoi(line.c_str() + 11), 1, 30) : 10;
            LOG_WARN("Lab: stopping the game for %d s on purpose", seconds);
            Sleep(seconds * 1000);
            return "stopped " + std::to_string(seconds) + " s";
        }
        if (line == "modfix cancel")
        {
            if (!g_coop.DownloadingMods())
                return "not downloading";
            g_coop.CancelModFix();
            return "cancelled";
        }
        if (line == "quitgame")
        {
            g_quitSoon = true;
            return "quitting";
        }
        if (line == "loadwatch")
        {
            g_loadWatch = !g_loadWatch;
            return g_loadWatch ? "watching loads" : "not watching loads";
        }
        if (line == "regwatch" || _strnicmp(line.c_str(), "regwatch ", 9) == 0)
        {
            std::string answer;
            const char* p = line.c_str() + 8;
            char* end = nullptr;
            for (unsigned long site = std::strtoul(p, &end, 16); end != p; site = std::strtoul(p, &end, 16))
            {
                std::string why;
                char at[16];
                std::snprintf(at, sizeof(at), "%08lX", site);
                if (!dev::WatchCallSite(site, why))
                    answer += std::string("not ") + at + ": " + why + "; ";
                p = end;
            }
            answer += dev::RegisterWatchReport();
            LOG_INFO("Register watch: %s", answer.c_str());
            return answer;
        }
        if (_strnicmp(line.c_str(), "eval ", 5) == 0)
            return g_worldLoaded ? game::Evaluate(line.c_str() + 5) : "no world loaded";
        if (_strnicmp(line.c_str(), "note ", 5) == 0)
            return "noted";
        if (_strnicmp(line.c_str(), "healhold ", 9) == 0 && g_worldLoaded)
        {
            char* end = nullptr;
            unsigned long id = std::strtoul(line.c_str() + 9, &end, 10);
            unsigned long ms = end && *end ? std::strtoul(end, nullptr, 10) : 2500;
            coop::Pose at;
            if (id > 255 || !g_coop.Remotes().count(static_cast<uint8_t>(id)) ||
                !game::GetPose(g_standIns.Character(static_cast<uint8_t>(id)), at))
                return "healhold <player id> [ms]: no such player's character here";
            coop::Pose to = at;
            to.x = at.x + 80 * std::sin(at.heading);
            to.y = at.y + 80 * std::cos(at.heading);
            to.heading = at.heading + 3.14159265f;
            game::Move(game::Player(), to);
            g_labHoldUntil = GetTickCount() + std::min<unsigned long>(ms, 10000);
            return "holding";
        }
        if (_strnicmp(line.c_str(), "activate ", 9) == 0 && g_worldLoaded)
        {
            TESObjectREFR* on = game::LookupRef(std::strtoul(line.c_str() + 9, nullptr, 16));
            if (on)
                game::Dialogue::LabOwnActivate();
            return !on ? "activate <ref id, hex>: no such reference here" :
                game::LabActivate(on) ? "activated" : "not activated";
        }
        if (_strnicmp(line.c_str(), "terminalpick ", 13) == 0 && g_worldLoaded)
            return g_terminals.LabPick(std::atoi(line.c_str() + 13));
        if (_strnicmp(line.c_str(), "evalon ", 7) == 0 && g_worldLoaded)
        {
            char* rest = nullptr;
            TESObjectREFR* on = game::LookupRef(std::strtoul(line.c_str() + 7, &rest, 16));
            if (!on || *rest != ' ')
                return "evalon <ref id, hex> <expression>: no such reference here";
            return game::Evaluate(rest + 1, on);
        }
#ifdef NVCOOP_LAB
        if (_strnicmp(line.c_str(), "labintalk ", 10) == 0 && g_worldLoaded)
        {
            TESObjectREFR* npc = game::LookupRef(std::strtoul(line.c_str() + 10, nullptr, 16));
            return !npc ? "labintalk <ref id, hex>: no such reference here" : game::LabInTalk(npc) ? "yes" : "no";
        }
#endif
        if (_strnicmp(line.c_str(), "killhere ", 9) == 0 && g_worldLoaded)
        {
            // a kill in our game alone, which a friend's own scripts may no longer do to an NPC the host runs
            TESObjectREFR* npc = game::LookupRef(std::strtoul(line.c_str() + 9, nullptr, 16));
            return !npc ? "killhere <ref id, hex>: no such reference here" :
                game::LabKillHere(npc) ? "ran" : "the console didn't take it";
        }
        if (_strnicmp(line.c_str(), "labopen ", 8) == 0 && g_worldLoaded)
        {
            // labopen <host's NPC, hex> <2 pickpocket | 3 companion>: its items' screen, as the game opens it
            unsigned hostRef = 0;
            int mode = 0;
            if (sscanf_s(line.c_str() + 8, "%x %d", &hostRef, &mode) != 2)
                return "labopen <host's NPC, hex> <2 pickpocket | 3 companion>";
            TESObjectREFR* npc = g_coop.GetRole() == coop::Role::Friend ? g_npcs.OurRefOf(hostRef) :
                game::LookupRef(hostRef);
            if (!npc || !game::IsActor(npc))
                return "no such NPC here";
            game::OpenContainerScreen(npc, mode);
            return "asked";
        }
#ifdef NVCOOP_LAB
        if (_strnicmp(line.c_str(), "labclick ", 9) == 0 && g_worldLoaded)
        {
            // labclick <item, hex> <count, below 0 to take>: in the open item screen, as a click, with the game's roll
            char* rest = nullptr;
            uint32_t item = std::strtoul(line.c_str() + 9, &rest, 16);
            return game::LabScreenMove(item, std::atoi(rest));
        }
#endif
        if (_strnicmp(line.c_str(), "labholds ", 9) == 0 && g_worldLoaded)
        {
            // labholds <host's NPC, hex>: the weapon it holds, what it wears, whether it's our companion here, and
            // whether its items' screen is open
            uint32_t hostRef = std::strtoul(line.c_str() + 9, nullptr, 16);
            TESObjectREFR* npc = g_coop.GetRole() == coop::Role::Friend ? g_npcs.OurRefOf(hostRef) :
                game::LookupRef(hostRef);
            if (!npc || !game::IsActor(npc))
                return "no such NPC here";
            char one[64];
            std::snprintf(one, sizeof(one), "weapon=%08X teammate=%d open=%d worn=", game::HeldWeaponId(npc),
                game::IsTeammate(npc) ? 1 : 0, game::OpenContainer() == npc ? 1 : 0);
            std::string out = one;
            for (const net::WornItem& w : game::WornGear(npc))
            {
                std::snprintf(one, sizeof(one), "%08X,", w.item);
                out += one;
            }
            return out;
        }
        if (line == "labcontrols" && game::Player())   // our player's switched-off controls, as the game's own bits
        {
            char bits[16];
            std::snprintf(bits, sizeof(bits), "off=%02X", game::PlayerDisabledControls());
            return bits;
        }
        if (_strnicmp(line.c_str(), "labfollow ", 10) == 0 && g_worldLoaded)   // <host's companion, hex>: follow me
        {
            g_coop.OrderCompanion(std::strtoul(line.c_str() + 10, nullptr, 16), net::CompanionOrderKind::FollowMe);
            return "ordered";
        }
        if (_strnicmp(line.c_str(), "boxmove ", 8) == 0 && g_worldLoaded)
        {
            // as the loot screen moves items: <count> below 0 takes that many from the container (or body) to our
            // player, above 0 puts that many of ours in; only as many as there are
            char* rest = nullptr;
            TESObjectREFR* box = game::LookupRef(std::strtoul(line.c_str() + 8, &rest, 16));
            uint32_t item = std::strtoul(rest, &rest, 16);
            long n = std::strtol(rest, nullptr, 10);
            if (!box || !item || !n || !game::Player())
                return "boxmove <container ref, hex> <item, hex> <count, below 0 to take>: not that";
            TESObjectREFR* from = n < 0 ? box : game::Player();
            TESObjectREFR* to = n < 0 ? game::Player() : box;
            std::vector<game::Item> items;
            int32_t have = 0;
            if (game::Contents(from, items))
                for (const auto& i : items)
                    if (i.id == item)
                        have += i.count;
            int32_t moved = std::min<int32_t>(have, n < 0 ? -n : n);
            if (moved > 0)
            {
                game::ChangeItemNow(from, {item, -moved, net::kNoCondition, 0});
                game::ChangeItemNow(to, {item, moved, net::kNoCondition, 0});
                game::RefreshItemList();
            }
            return "moved " + std::to_string(moved);
        }
        if (_strnicmp(line.c_str(), "boxcondition ", 13) == 0 && g_worldLoaded)
        {
            // all of <item> in the container is at <condition> (percent) from now on, in this game alone
            char* rest = nullptr;
            TESObjectREFR* box = game::LookupRef(std::strtoul(line.c_str() + 13, &rest, 16));
            uint32_t item = std::strtoul(rest, &rest, 16);
            long to = std::strtol(rest, nullptr, 10);
            std::vector<game::Item> items;
            if (!box || !item || to < 1 || to > 100 || !game::Contents(box, items))
                return "boxcondition <container ref, hex> <item, hex> <condition, 1 to 100>: not that";
            int32_t changed = 0;
            for (const auto& i : items)
                if (i.id == item && i.health != net::kNoCondition)
                {
                    game::ChangeItemNow(box, {item, -i.count, i.health, i.mods});
                    game::ChangeItemNow(box, {item, i.count, static_cast<uint8_t>(to), i.mods});
                    changed += i.count;
                }
            return "changed " + std::to_string(changed);
        }
        if (_strnicmp(line.c_str(), "trade ", 6) == 0 && g_worldLoaded)
        {
            // as the barter screen's accept: <count> of <item> from the container to our player and <caps> caps from
            // our player into it, in the same frame (negative counts the other way); no checks, like a stale screen
            char* rest = nullptr;
            TESObjectREFR* box = game::LookupRef(std::strtoul(line.c_str() + 6, &rest, 16));
            uint32_t item = std::strtoul(rest, &rest, 16);
            long n = std::strtol(rest, &rest, 10);
            long caps = std::strtol(rest, nullptr, 10);
            if (!box || !item || !n || !game::Player())
                return "trade <container ref, hex> <item, hex> <count bought> <caps paid>: not that";
            game::ChangeItemNow(box, {item, static_cast<int32_t>(-n), net::kNoCondition, 0});
            game::ChangeItemNow(game::Player(), {item, static_cast<int32_t>(n), net::kNoCondition, 0});
            game::ChangeItemNow(game::Player(), {game::ids::kCaps, static_cast<int32_t>(-caps), net::kNoCondition, 0});
            game::ChangeItemNow(box, {game::ids::kCaps, static_cast<int32_t>(caps), net::kNoCondition, 0});
            game::RefreshItemList();
            return "traded";
        }
        if (line == "closemenu")
        {
            game::CloseMenu();
            return "closed";
        }
        if (_strnicmp(line.c_str(), "on ", 3) == 0 && g_worldLoaded)
        {
            char* rest = nullptr;
            TESObjectREFR* on = game::LookupRef(std::strtoul(line.c_str() + 3, &rest, 16));
            if (!on || *rest != ' ')
                return "on <ref id, hex> <console line>: no such reference here";
            return game::RunConsoleLine(rest + 1, on) ? "ran" : "the console didn't take it";
        }
        return game::RunConsoleLine(line.c_str()) ? "ran" : "the console didn't take it";
    }

    void RunLabLines()
    {
        uint32_t id;
        std::string line;
        for (int i = 0; i < 4 && !g_loadingSave && g_lab.TakeCommand(id, line); ++i)
            g_lab.Reply(id, RunLabLine(std::move(line)));
    }

    bool g_deferredInitDone = false;

    struct FrameCost
    {
        double sumMs = 0, mostMs = 0;
        uint32_t frames = 0, nextLogAt = 0;
    } g_frameCost;

    enum FramePart
    {
        kPartMenus, kPartNetwork, kPartPlayer, kPartPlayers, kPartNpcs, kPartDoors, kPartContainers, kPartItems,
        kPartQuests, kPartDialogue, kPartCompanions, kPartRadio, kPartSettings, kPartModes, kPartChat, kPartVoice,
        kPartScripted, kPartSaves, kPartRecorder, kPartCount
    };
    const char* const kPartNames[kPartCount] = {"menus", "network", "player", "players", "NPCs", "doors", "containers",
        "items", "quests", "dialogue", "companions", "radio", "settings", "modes", "chat", "voice", "scripted", "saves",
        "recorder"};
    coop::FrameParts g_frameParts;

    struct PartClock
    {
        void Done(FramePart part)
        {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double ms = QpcMs(m_last, now);
            g_frameParts.Add(part, ms);
            m_lastFrame[part] += ms;
            m_last = now;
        }
        double m_lastFrame[kPartCount] = {};
        LARGE_INTEGER m_last{};
    } g_partClock;

    void EveryFrameWork();

    struct Hitches { uint32_t count = 0; double longestMs = 0; uint32_t nextLineAt = 0; } g_hitches;
    double g_lastOursMs = 0;

    void WatchHitches()
    {
        static LARGE_INTEGER s_last{};
        LARGE_INTEGER at;
        QueryPerformanceCounter(&at);
        double gap = s_last.QuadPart ? QpcMs(s_last, at) : 0;
        s_last = at;
#ifdef NVCOOP_LAB
        if (g_labFrames.on && gap > 0 && g_worldLoaded && !g_loadingSave && !game::InLoadingScreen() && !game::InMenuMode())
        {
            ++g_labFrames.frames;
            g_labFrames.sumMs += gap;
            g_labFrames.longestMs = (std::max)(g_labFrames.longestMs, gap);
            ++g_labFrames.steps[(std::min)(1999, static_cast<int>(gap * 10))];
        }
#endif
        if (gap < 50 || !g_worldLoaded || g_loadingSave || game::InLoadingScreen())
            return;
        Hitches& h = g_hitches;
        ++h.count;
        h.longestMs = gap > h.longestMs ? gap : h.longestMs;
        uint32_t now = GetTickCount();
        if (!coop::IsDue(now, h.nextLineAt))
            return;
        h.nextLineAt = now + 1000;
        int biggest = 0;
        for (int i = 1; i < kPartCount; ++i)
            if (g_partClock.m_lastFrame[i] > g_partClock.m_lastFrame[biggest])
                biggest = i;
        char open[96], menus[128] = "";
        game::OpenMenus(open, sizeof(open));
        if (game::InMenuMode())
            std::snprintf(menus, sizeof(menus), "; a menu is up (%s)", open);
        LOG_INFO("Hitch: a frame took %.0f ms; NVCoop %.1f ms of it (most: %s, %.1f ms)%s", gap, g_lastOursMs,
            kPartNames[biggest], g_partClock.m_lastFrame[biggest], menus);
    }

    void EveryFrame()
    {
#ifdef NVCOOP_LAB
        // test copies: only when the pause menu is alone; closing the top menu during a conversation
        // closes the conversation instead and leaves the game stuck in menu mode
        static uint32_t s_talkedAt = 0;
        if (g_worldLoaded && game::InDialogue())
            s_talkedAt = GetTickCount();
        if (g_worldLoaded && dev::FocusInputFrame(game::MenuOpen(1013)) && game::OnlyPauseMenuUp() &&
            GetTickCount() - s_talkedAt > 3000)
        {
            static uint32_t s_escAt = 0;
            if (GetTickCount() - s_escAt > 1500)
            {
                s_escAt = GetTickCount();
                static int s_closed = 0;
                if (s_closed++ < 20)
                    LOG_INFO("Focus input: closed the pause menu that switching windows opened");
                dev::HoldKey(0x01, true, 80);   // DIK_ESCAPE
            }
        }
#endif
        StartQueuedLoad();
        WatchHitches();
        game::SwimTableOverruns();
        if (g_lab.Running())
            RunLabLines();
#ifdef NVCOOP_LAB
        LabWalkFrame();
        game::LabWeaponFrame();
#endif
        static bool s_escapeHooked = false;
        if (g_deferredInitDone && !s_escapeHooked)
        {
            s_escapeHooked = true;
            game::KeepWorldRunningInEscapeMenu();
            game::TakeOverLevelUpSkillPoints();
            game::TakeOverLevelUpPerks();
            game::FixRemoveAllItemsTakeOff();
            game::GuardReloadWithoutWeapon();
            game::GuardPatrolWithoutRef();
            game::GuardSwimTable();
            game::GuardWaterList();
            game::GuardLateHelmets();
            game::GuardAttachCellLock();
            game::GuardWeaponWish();
            game::GuardLightQueue();
            game::GuardWalks();
            game::HoldPeopleUp();
            game::KeepToTheirOwnGround();
#ifdef NVCOOP_LAB
            game::WatchCellLocks();
#endif
            game::GuardMoveWithoutController();
            game::GuardFollowerLists();
            game::GuardRegionsWithoutCell();
            game::GuardCombatGroups();
            game::GuardBodyCopies();
            game::GuardBodySwaps();
            game::GuardWeaponChanges();
            game::GuardFreedIdles();
            game::GuardLeftBodies();
            game::GuardLoadedScripts();
            game::FixCellWait();
            game::FixTaskCancel();
            game::FixVertexBuffers();
            game::FixTextureTable();
            game::FixTalkEnd();
            game::GuardTexturePurge();
            game::FixPhysicsList();
            game::GuardBodyAdds();
            game::GuardPhysicsQueue();
            game::GuardListShrink();
            game::GuardDoorsUsedByNobody();
            game::FixChildFinished();
            game::KeepLoadLevel();
#ifdef NVCOOP_LAB
            dev::WatchHalfLoaded();
#endif
            game::InstallEngineGuards();
        }
        game::LogEngineGuards(GetTickCount());
        game::EscapeMenuLive(g_coop.InGame());
        if (g_coop.InGame() && g_worldLoaded && !g_loadingSave)
            game::KeepVatsFeel();
#ifdef NVCOOP_LAB
        if (!g_config.testWindow)   // enlarging it over the screen also brings it to the front
#endif
        if (g_config.borderless)
            display::Update();
#ifdef NVCOOP_LAB
        if (g_config.testWindow)
            dev::KeepTestWindowAside();
        if (g_labScriptMs > 0 && g_worldLoaded && !g_loadingSave)
            game::LabRunScripts(g_labScriptMs);
        dev::KeepTestMuted();   // TestMute=1
        if (g_worldLoaded && !g_loadingSave)
            dev::CheckHalfLoaded("frame");
#endif
        dev::EveryFrame();
        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
        g_partClock.m_last = start;
        for (double& part : g_partClock.m_lastFrame)
            part = 0;
        EveryFrameWork();
        QueryPerformanceCounter(&g_partClock.m_last);
        UpdateMarks();
        g_partClock.Done(kPartRecorder);
        QueryPerformanceCounter(&end);
        double ms = QpcMs(start, end);
        g_lastOursMs = ms;
        FrameCost& c = g_frameCost;
        c.sumMs += ms;
        c.mostMs = ms > c.mostMs ? ms : c.mostMs;
        ++c.frames;
        uint32_t now = GetTickCount();
        if (!coop::IsDue(now, c.nextLogAt))
            return;
        if (c.nextLogAt && g_coop.InGame())
        {
            AddressSpace a = GetAddressSpace();
            LOG_INFO("Frame cost: NVCoop took %.2f ms a frame on average (most %.2f) over %u frames; %u frames over 50 "
                "ms in all (longest %.0f); address space %u MB free of %u", c.sumMs / c.frames, c.mostMs, c.frames,
                g_hitches.count, g_hitches.longestMs, a.freeMb, a.totalMb);
            g_hitches.count = 0;
            g_hitches.longestMs = 0;
            std::string parts = g_frameParts.Report(kPartNames, kPartCount, c.frames, 0.02, 1.0);
            if (!parts.empty())
                LOG_INFO("Frame cost by part (ms a frame): %s", parts.c_str());
        }
        else
            g_frameParts = coop::FrameParts{};
        c = FrameCost{0, 0, 0, now + 30000};
    }

    void WatchLoading()
    {
        static uint32_t last = 0;
        static bool wasLoading = false;
        uint32_t now = GetTickCount();
        bool loading = g_worldLoaded && game::InLoadingScreen();
        if (last && now - last > 300)
            LOG_INFO("Load watch: %u ms since the last frame (world %d, loading screen %d)", now - last, g_worldLoaded,
                loading);
        if (loading != wasLoading)
            LOG_INFO("Load watch: loading screen %s", loading ? "up" : "gone");
        wasLoading = loading;
        last = now;
    }

    bool g_frozen = false;
    uint32_t g_nextFreezeNotice = 0;

    void UpdateFreeze(uint32_t now)
    {
        bool frozen = g_coop.InGame() && g_coop.Frozen();
        if (frozen && coop::IsDue(now, g_nextFreezeNotice))
        {
            g_nextFreezeNotice = now + 3000;
            game::SetWorldSpeed(0.0001f);
            game::Notify(("Waiting for " + g_coop.NameOf(g_coop.FrozenFor()) + " to finish loading...").c_str(), 3);
        }
        if (frozen == g_frozen)
            return;
        g_frozen = frozen;
        LOG_INFO("Loading: %s", frozen ? "the world waits" : "the world goes on");
        if (!frozen)
        {
            game::SetWorldSpeed(1.0f);
            g_nextFreezeNotice = 0;
        }
    }

    void EveryFrameWork()
    {
        game::FaceToneFrame();
        if (g_loadWatch)
            WatchLoading();
        g_coop.Update();
        g_partClock.Done(kPartNetwork);
        std::string refused = g_coop.TakeRejectReason();
        if (!refused.empty())
            game::Notify(("Couldn't join: " + refused).c_str(), 10);
        std::string modReport = g_coop.TakeModReport();
        if (!modReport.empty() && !(g_menuMatched && g_worldLoaded))
            game::ShowMessage(modReport);
        if (g_modScan.valid() && g_modScan.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            if (g_worldLoaded)
                ConnectCoop();
            else
            {
                g_modScan.get();
                LOG_INFO("Mods read, but the world they were read for is gone: co-op starts with the next one");
            }
        }
        game::RetryMessageBoxes();
        FixMods(GetTickCount());
        CheckModsAtMenu(GetTickCount());
        AskAboutJoins();
        MainMenuClicks();
#ifdef NVCOOP_LAB
        if (g_config.testWindow)
            game::RunInBackground(true);   // test copies keep running behind other windows
#endif
        static bool s_inCoop = false, s_wasRunning = false;
        if ((g_coop.GetRole() != coop::Role::None) != s_inCoop)
        {
            s_inCoop = !s_inCoop;
            if (s_inCoop)
                s_wasRunning = game::RunInBackground(true);
            else
                game::RunInBackground(s_wasRunning);
            LOG_INFO("Background: the game %s when it isn't the active window", s_inCoop || s_wasRunning ?
                "keeps running" : "pauses again");
        }
        static bool s_shownHosting = false;
        bool hosting = g_coop.GetRole() == coop::Role::Host;
        static coop::SaveMode s_shownMode;
        if ((hosting != s_shownHosting || (hosting && !(s_shownMode == g_ourMode))) && game::SteamReady())
        {
            s_shownHosting = hosting;
            s_shownMode = g_ourMode;
            game::SetHostingOnSteam(hosting, coop::Describe(g_ourMode));
        }
        if (g_coop.TakeAskingHost())
            game::Notify("Co-op: asking the host to let you in...", 5);
        g_partClock.Done(kPartMenus);
        if (!g_worldLoaded)
            return;
        static bool s_deathHold = false;
        int lifeState = game::LifeState(game::Player());
        if (coop::DeathLoadMayCome(lifeState) != s_deathHold)
        {
            s_deathHold = !s_deathHold;
            LOG_INFO(s_deathHold ? "Death: our player is dying or dead (life state %d); our world work waits for the "
                "game's load" : "Death: over (life state %d); our world work goes on", lifeState);
        }
        if (s_deathHold)
            return;

        uint32_t now = GetTickCount();
        game::UpdateInventoryGate(now);
        UpdateFreeze(now);
        game::PutGateDoorsBack(now);
        g_mirror.Update(now);
        g_inspector.Update(now);
        if ((g_startSoon || g_waitingForIntro) && coop::IsDue(now, g_nextIntroCheck))
        {
            g_startSoon = false;
            g_nextIntroCheck = now + 2000;
            TryStartCoop();
        }

        for (const game::Hit& hit : game::TakeHits())
        {
            TESObjectREFR* target = game::LookupRef(hit.targetRef);
            TESObjectREFR* attacker = game::LookupRef(hit.attackerRef);
            int friendId = g_standIns.PlayerIdOf(target);
            if (target && target == game::Player())
            {
                if (g_coop.GetRole() == coop::Role::Friend && g_coop.InGame())
                {
                    game::ChangeHealth(target, hit.damage);
                    g_tally.undone.Add(hit.damage);
                    LOG_DEBUG("Undid a hit on us by our copy %08X (%.1f)", hit.attackerRef, hit.damage);
                }
                continue;
            }
            if (friendId < 0)
            {
                if (attacker == game::Player())
                {
                    if (g_coop.GetRole() == coop::Role::Host && game::IsActor(target) && !game::IsTeammate(target))
                    {
                        g_threats.Hurt(hit.targetRef, coop::kHostPlayerId, hit.damage, now);
                        g_killCredits.Hit(hit.targetRef, coop::kHostPlayerId, now);
                    }
                    uint32_t hostRef = g_npcs.HostRefOf(hit.targetRef);
                    if (!hostRef)
                        continue;
                    g_coop.ReportHit(hostRef, hit.damage, hit.killed);
                    if (g_coop.GetRole() == coop::Role::Friend)
                        g_tally.sent.Add(hit.damage);
                }
                continue;
            }
            game::ChangeHealth(target, hit.damage);
            if (attacker == game::Player() && g_coop.SessionMode().friendlyFire)
            {
                LOG_DEBUG("Friendly fire: we hit player %d for %.1f", friendId, hit.damage);
                g_coop.ReportPlayerHit(static_cast<uint8_t>(friendId), hit.damage);
            }
            bool theirOwnMine = !game::IsActor(attacker) && g_mines.SparedFrom(friendId, now);
            if (g_coop.GetRole() == coop::Role::Host && attacker != game::Player() && !g_standIns.IsStandIn(attacker) &&
                !game::IsTeammate(attacker) && !theirOwnMine)
            {
                LOG_DEBUG("%08X hurt player %d for %.1f", hit.attackerRef, friendId, hit.damage);
                g_coop.DamagePlayer(static_cast<uint8_t>(friendId), hit.damage);
                g_tally.hurt.Add(hit.damage);
            }
        }
        for (const coop::HitReport& hit : g_coop.TakeHits())
            ApplyFriendHit(hit);
        if (float damage = g_coop.TakeDamage(); damage > 0)
        {
            damage = coop::DamageTaken(damage, EffectiveMode().mode == coop::GameMode::Balanced);
            game::ChangeHealth(game::Player(), -damage);
            g_tally.taken.Add(damage);
        }
        if (g_coop.InGame())
            LogCombat(now);
        static uint32_t s_nextHealthCheck = 0;
        static float s_health = 0, s_maxHealth = 0;
        bool healthFresh = coop::IsDue(now, s_nextHealthCheck);
        if (healthFresh)
        {
            s_nextHealthCheck = now + 100;
            s_health = game::Health(game::Player());
            s_maxHealth = game::MaxHealth(game::Player());
            if (g_downed)
                s_health = 0;
#ifdef NVCOOP_LAB
            if (g_labZeroUntil && !coop::IsDue(now, g_labZeroUntil))
                s_health = 0;
#endif
            g_coop.SetMyHealth(s_health, s_maxHealth);
        }

        coop::Pose me;
        if (!game::GetPose(game::Player(), me))
            return;
        me.flags = game::StanceFlags(game::Player());
        me.moves = game::MovementFlags(game::Player());
        if (game::IsJumping(game::Player()))
            me.moves |= coop::moves::kJump;
        static uint32_t s_nextModAnimLook = 0;
        static uint16_t s_runSpeed = 0;
        if (coop::IsDue(now, s_nextModAnimLook))
        {
            s_nextModAnimLook = now + 100;
            float run = game::CachedRunSpeed(game::Player());
            if (run > 0)
                s_runSpeed = static_cast<uint16_t>(run < 65535 ? run + 0.5f : 65535);
            g_coop.SetMyModAnims(game::ModAnimFiles(game::Player()));
        }
        me.runSpeed = s_runSpeed;
        g_coop.SetSplitZones(g_config.farCells && g_config.farAreas);
        if (net::HeadingTo to = game::TakeDoorTrip(); to.space)
            g_coop.NoteDoorTrip(to, now);
        g_coop.SetMyPose(me);
        if (g_coop.InGame())
            FollowGroup(now);
        static uint32_t s_nextGearCheck = 0;
        if (coop::IsDue(now, s_nextGearCheck))
        {
            s_nextGearCheck = now + 500;
            g_coop.SetMyGear(game::PlayerGear());
        }
        for (const game::SeenExplosion& e : game::TakeExplosions())
            if (g_coop.InGame() && coop::ShareExplosion(g_coop.GetRole() == coop::Role::Host, e.ours, e.objectsOwn))
                g_coop.ShareExplosion({e.form, e.space, e.x, e.y, e.z});
        for (const net::ExplosionAt& e : g_coop.TakeExplosions())
            if (e.space == me.space && std::hypot(e.x - me.x, e.y - me.y) < MaxHitDistance() &&
                !g_mines.BlewNear(e.x, e.y, e.z, now))
            {
                bool shown = game::ShowExplosion(e.form, e.space, e.x, e.y, e.z);
                LOG_DEBUG("Explosions: %s %08X at %.0f, %.0f, %.0f", shown ? "showing" : "couldn't show", e.form, e.x,
                    e.y, e.z);
            }
        game::MyAttack mine = game::TakeMyAttacks();
        if (mine.shots || mine.reload)
        {
            g_coop.Attack(mine.shots, false, mine.reload);
            g_mirror.Attack(mine.shots, false, mine.reload);
        }
        if (mine.release)
        {
            g_coop.Attack(0, true);
            g_mirror.Attack(0, true);
        }
        g_partClock.Done(kPartPlayer);
        UpdateThreats(now, me);
        UpdateFighting(now);
        static int s_fovSet = 0;
        if (g_fovAfterLoad || g_config.fieldOfView != s_fovSet)
        {
            if ((!g_config.fieldOfView && !s_fovSet) || game::SetFieldOfView(g_config.fieldOfView))
            {
                s_fovSet = g_config.fieldOfView;
                g_fovAfterLoad = false;
            }
        }
        static uint32_t s_nextLooksLook = 0;
        if (g_coop.InGame() && coop::IsDue(now, s_nextLooksLook))
        {
            s_nextLooksLook = now + 5000;
            net::PlayerLooks looks;
            if (game::ReadMyLooks(looks))
                g_coop.SetMyLooks(looks);
        }
        UpdateReinforcements(now);
        UpdateLootThinning(now);
        for (const coop::AttackReport& attack : g_coop.TakeAttacks())
            g_standIns.Attack(attack.playerId, attack.shots, attack.release, attack.reload);
        if (g_coop.InGame())
        {
            g_cutscene = (game::PlayerDisabledControls() & 1) && !g_downed && !g_waitForHostLoad;
            g_standIns.Update(g_coop, now, me, g_cutscene);
        }
        else
        {
            g_cutscene = false;
            g_standIns.RemoveAll();
        }
        {
            static std::vector<coop::Pose> others;
            others.clear();
            if (g_coop.InGame())
                for (const auto& [id, remote] : g_coop.Remotes())
                    if (coop::Pose p; remote.motion.Sample(now, p))
                        others.push_back(p);
            game::SetOthersAt(others);
        }
        g_partClock.Done(kPartPlayers);
        game::StepSecondWorld();
        game::UpdateFarCells(now);
        game::NoteOwnBody(now);
        {
            static std::vector<coop::FriendAway> away;   // in an outdoor world we aren't in
            static bool s_farShort = false;
            away.clear();
            static std::vector<coop::FriendCell> farFriends;
            static std::vector<coop::FriendPlace> inside;
            static std::vector<uint32_t> anchors;
            farFriends.clear();
            inside.clear();
            anchors.clear();
            bool host = g_coop.GetRole() == coop::Role::Host;
            bool hosting = g_config.farCells && g_config.farAreas && host && g_coop.InGame();
            if (host)
                for (const auto& [id, remote] : g_coop.Remotes())
                {
                    if (coop::Pose p; hosting && remote.motion.Sample(now, p))
                    {
                        if (p.space == game::OutdoorWorldId())
                            farFriends.push_back({id, static_cast<int>(std::floor(p.x / 4096.0f)),
                                static_cast<int>(std::floor(p.y / 4096.0f))});
                        else if (p.space != me.space && game::IsInteriorPlace(p.space))
                            inside.push_back({id, p.space});
                        else if (game::IsOtherWorld(p.space, g_config.secondWorld))
                            away.push_back({id, p.space, static_cast<int>(std::floor(p.x / 4096.0f)),
                                static_cast<int>(std::floor(p.y / 4096.0f))});
                    }
                    if (TESObjectREFR* who = g_standIns.Character(id))
                        anchors.push_back(game::RefId(who));
                }
            static std::vector<std::pair<uint8_t, net::HeadingTo>> headings;
            headings.clear();
            if (hosting && g_loadAhead)
                for (const auto& [id, remote] : g_coop.Remotes())
                    if (net::HeadingTo to; g_coop.HeadingOf(id, now, to))
                        headings.push_back({id, to});
            coop::FarMemory memory;
            if (hosting && (!farFriends.empty() || !inside.empty() || !headings.empty() || !away.empty() ||
                game::SecondWorldRuns()))
                memory = WatchMemory();
            coop::Room room = coop::RoomForMore(memory);
            if (room != coop::Room::None)   // ahead of a friend going through a door: only while there is room
                for (const auto& [id, to] : headings)
                {
                    if (to.space == game::OutdoorWorldId())
                        farFriends.push_back({id, static_cast<int>(std::floor(to.x / 4096.0f)),
                            static_cast<int>(std::floor(to.y / 4096.0f))});
                    else if (to.space != me.space && game::IsInteriorPlace(to.space))
                        inside.push_back({id, to.space});
                    else if (game::IsOtherWorld(to.space, g_config.secondWorld) &&
                        std::none_of(away.begin(), away.end(), [id](const coop::FriendAway& a) { return a.id == id; }))
                        away.push_back({id, to.space, static_cast<int>(std::floor(to.x / 4096.0f)),
                            static_cast<int>(std::floor(to.y / 4096.0f))});
                }
            if (g_labOldRoom && memory.known)
                room = memory.freeMb < 795 ? coop::Room::None : coop::Room::Some;   // over 3300 of 4095 MB used
            const bool second = game::UpdateSecondWorld(hosting && g_config.secondWorld != 0, away, memory, s_farShort, now);
            NoteOtherWorldMemory(hosting && memory.known && !second, memory, now);
            game::CheckFreedHeap();   // lab only
            if (!game::SecondWorldRuns())   // it has its own looks
                game::CheckFreedPhysics("a frame of ours");   // lab only
            bool cells = game::UpdateFarArea(hosting, farFriends, room, now);
            bool interiors = game::UpdateFarInteriors(hosting, inside, room, now, !cells);
#ifdef NVCOOP_LAB
            dev::LookAtFloors(now);
#endif
            s_farShort = !(cells && interiors);
            NoteFarMemory(hosting && memory.known && !(cells && interiors), memory, now);   // memory: looked at only while hosting friends far away
            game::KeepFarActorsInPlace(hosting && (!farFriends.empty() || !inside.empty() || game::SecondWorldRuns()), anchors);
            game::SetDetectionAnchors(anchors);
        }
        if (g_coop.GetRole() == coop::Role::Host)
            KillFriendsKills(now);
        if (g_coop.GetRole() == coop::Role::Host || !g_coop.InGame())
            g_npcs.CleanLeftovers(g_coop, now, g_standIns);
        if (g_coop.GetRole() == coop::Role::Host)
        {
            g_npcs.Share(g_coop, now, me, g_standIns);
            g_npcs.UpdateBodies(g_coop, me, now);
        }
        else if (g_coop.InGame())
        {
            g_npcs.Update(g_coop, now, me, g_standIns);
            g_npcs.UpdateBodies(g_coop, me, now);
            g_npcs.CheckDesyncs(g_coop, now, me);
            static coop::AwayNotice s_away;
            s_away.Quiet(now);
            if (std::optional<bool> run = g_coop.TakeMyPlaceRun())
            {
                coop::AwayNotice::Say say = s_away.Heard(*run, now, me.space);
                if (say != coop::AwayNotice::Say::Nothing)
                {
                    const char* text = say == coop::AwayNotice::Say::NotRun ?
                        "Co-op: the host's game isn't running this area. People and creatures here stand still until the host comes." :
                        "Co-op: the host's game is running this area now.";
                    LOG_INFO("Areas: told our player: %s", text);
                    game::Notify(text, 8);
                }
            }
            for (const net::NpcAttack& attack : g_coop.TakeNpcAttacks())
                g_npcs.Attack(attack.ref, attack.shots, attack.reload, attack.release);
        }
        else
            g_npcs.ReleaseAll();
        g_partClock.Done(kPartNpcs);
        static uint32_t s_nextDesyncNotice = 0;
        for (const std::string& text : g_coop.TakeDesyncNotices())
        {
            if (g_config.desyncNotices && coop::IsDue(now, s_nextDesyncNotice))
            {
                s_nextDesyncNotice = now + 20000;
                game::Notify(text.c_str(), 6);
            }
        }
        g_partClock.Done(kPartNpcs);
        RecordRows(now);
        g_partClock.Done(kPartRecorder);
        g_doors.Update(g_coop, now, &g_progress, g_standIns);
        g_mines.Update(g_coop, g_standIns, now);
        g_partClock.Done(kPartDoors);
        {
            TESObjectREFR* open = game::OpenContainer();
            game::SetContainersInUse(coop::ContainersInUse(open ? game::RefId(open) : 0,
                g_coop.GetRole() == coop::Role::Host ? g_coop.ViewedContainers() : std::vector<uint32_t>{},
                coop::ContainerGuard::kMax));
        }
        g_containers.Update(g_coop, now, g_npcs);
        g_partClock.Done(kPartContainers);
        g_items.Update(g_coop, now);
        g_partClock.Done(kPartItems);
        game::UpdateAreas(g_coop, now);   // before what the same script tells the host about quests
        g_quests.Update(g_coop, now);
        game::UpdatePartyItems(g_coop, now);
        g_objects.Update(g_coop, now);
        game::UpdateTriggers(g_coop.InGame());
        game::UpdateGates(g_coop, g_config.secondWorld != 0, g_downed, now);
        game::UpdateScreen(g_coop, now);
        g_partClock.Done(kPartQuests);
        game::Dialogue::TalkLogSettings talkLog;
        talkLog.on = g_config.talkLog;
        talkLog.size = g_config.talkLogSize;
        talkLog.place = g_config.talkLogPlace;
        talkLog.x = g_config.talkLogX;
        talkLog.y = g_config.talkLogY;
        talkLog.width = g_config.talkLogWidth;
        talkLog.alignRight = g_config.talkLogAlign == 1;
        talkLog.preview = g_config.talkLogPreview;
        talkLog.lines = g_config.talkLogLines;
        talkLog.seconds = g_config.talkLogSeconds;
        talkLog.gap = g_config.talkLogGap;
        talkLog.range = g_config.talkLogRange;
        talkLog.dividers = g_config.talkLogDividers;
        talkLog.style = g_config.talkLogStyle;
        talkLog.hudColor = g_config.talkLogHudColor;
        talkLog.red = static_cast<uint8_t>(g_config.talkLogRed);
        talkLog.green = static_cast<uint8_t>(g_config.talkLogGreen);
        talkLog.blue = static_cast<uint8_t>(g_config.talkLogBlue);
        g_dialogue.SetTalkLog(talkLog);
        g_dialogue.SetLeaving(g_hasTravel);
        g_dialogue.Update(now);
        g_terminals.Update(now);
        g_activations.Update(now);
        g_partClock.Done(kPartDialogue);
        if (uint8_t player = 0; g_coop.GetRole() == coop::Role::Host)
        {
            uint32_t at = 0;
            if (g_dialogue.LastFriendLine(player, at) && now - at < 1000)
                g_companions.FriendLineRan(player, at);
        }
        g_companions.Update(g_coop, g_standIns, now);
        game::KeepHostNpcGuards();
        game::UpdateOnlookers(g_coop, g_standIns, now);
        g_partClock.Done(kPartCompanions);
        if (game::TakeScriptKill())
            g_coop.KilledByScript();
        bool radioFromHost = g_coop.GetRole() == coop::Role::Friend && g_coop.InGame() && g_config.syncRadio;
        game::RadioFromHost(radioFromHost);
        for (const auto& [station, line] : g_coop.TakeRadioLines())
            if (radioFromHost)
                game::HostRadioLine(line);
        game::UpdateRadios();
        g_partClock.Done(kPartRadio);
        FollowPlayerSettings(now);
        g_partClock.Done(kPartSettings);
        UpdateSaveMode();
        UpdateBalance();
        UpdateQuickStart(now);
        g_partClock.Done(kPartModes);
        UpdateChat();
        UpdatePings();
        g_partClock.Done(kPartChat);
        UpdateVoice();
        g_partClock.Done(kPartVoice);
        for (const game::RadioLineStart& p : game::TakeRadioLineStarts())
            if (g_coop.GetRole() == coop::Role::Host)
            {
                LOG_DEBUG("Radio: station %08X plays %08X part %u (line %zu of %zu)", p.station, p.info, p.part,
                    p.line + 1, p.run.size());
                g_coop.ShareRadioLine(net::RadioLine{p.station, p.info, 0, 0, static_cast<uint8_t>(p.part), p.run}, now);
            }
            else if (p.fromHost)
                LOG_DEBUG("Radio: station %08X plays the host's %08X", p.station, p.info);
        game::MirrorPlayerCommands(g_coop.GetRole() == coop::Role::Host && g_coop.InGame());
        game::ScreenFromHost(g_coop.GetRole() == coop::Role::Friend && g_coop.InGame());
        game::HostRunsNpc([](const TESObjectREFR* npc) { return g_npcs.CopiedFromHost(game::RefId(npc)); });
        for (const net::PlayerCommand& c : game::TakePlayerCommands())
        {
            if (c.kind == net::PlayerCommandKind::AddItem && g_coop.GetRole() == coop::Role::Host)
                game::GaveEveryone();
            g_coop.SharePlayerCommand(c);
        }
        for (const game::PatientCommand& p : game::TakePatientCommands())
            g_coop.SharePlayerCommandWith(p.player, p.command);
        for (uint8_t joiner : g_coop.TakeWelcomed())
        {
            std::vector<net::PlayerCommand> catchUp = game::GearForJoiner(joiner);
            for (const net::PlayerCommand& c : catchUp)
                g_coop.SharePlayerCommandWith(joiner, c);
            LOG_INFO("Gear: %s caught up on the gear lockers (%zu commands)", g_coop.NameOf(joiner).c_str(),
                catchUp.size());
        }
        if (g_worldLoaded && !g_loadingSave)
        {
            std::vector<game::PlayerCommandFor> commands;
            std::vector<std::pair<uint8_t, net::ScriptVar>> vars;
            std::vector<uint8_t> friends;
            for (const auto& [id, remote] : g_coop.Remotes())
                friends.push_back(id);
            game::UpdateSearches(now, friends, commands, vars);
            for (const game::PlayerCommandFor& c : commands)
                g_coop.SharePlayerCommandWith(c.player, c.command);
            for (const auto& [player, var] : vars)
                g_coop.SendScriptVars({var}, player);
        }
        static uint32_t s_nextRewardLook = 0;
        if (g_coop.InGame() && g_worldLoaded && !g_loadingSave && coop::IsDue(now, s_nextRewardLook))
        {
            s_nextRewardLook = now + 2000;
            game::UpdateRewardBoxes(g_coop.GetRole() == coop::Role::Host);
            game::UpdateRoomLocker();
        }
        if (g_scriptedHolds.Any() && g_worldLoaded && !g_loadingSave && !g_coop.InGame())
            for (const net::PlayerCommand& c : g_scriptedHolds.GiveBack())
                LOG_INFO("Scripted: the session is over; ended what the host's scripts held here (command %u, %08X, "
                    "switches %02X): %s", static_cast<unsigned>(c.kind), c.form, c.flags,
                    game::ApplyPlayerCommand(c) ? "done" : "couldn't");
        if (g_worldLoaded && !g_loadingSave)
            for (const net::PlayerCommand& c : g_coop.TakePlayerCommands())
                if (game::ApplyPlayerCommand(c))
                    g_scriptedHolds.Done(c);
                else
                    LOG_INFO("Scripted: couldn't do the host's command %u (%08X %08X) here",
                        static_cast<unsigned>(c.kind), c.form, c.ref);
        if (g_worldLoaded && !g_loadingSave)
            game::DoLineUses(now);
        g_partClock.Done(kPartScripted);
        if (g_coop.GetRole() == coop::Role::Friend)
            AskAboutCompanion(now);
        g_sleepWait.Update(now);
        if (g_coop.GetRole() == coop::Role::Friend)
            FollowHostSaves(now);
        else if (g_coop.GetRole() == coop::Role::Host)
            ServeFriendSaves();
        g_progress.Update(g_coop, now);
        UpdatePartyPerks(now);
        Teleporter(now);
        ShareFurnitureAnim(now);
        UpdateDowned(now, me, s_health, s_maxHealth, healthFresh);
        UpdateReviveBar(now);
        game::HideTalkPromptOnFriends();

        if (coop::IsDue(now, g_nextMadeCheck))
        {
            g_nextMadeCheck = now + 1000;
            std::vector<uint32_t> made = g_standIns.RefIds();
            for (uint32_t id : g_npcs.MadeRefIds())
                made.push_back(id);
            for (uint32_t id : game::ParkedRefIds())
                made.push_back(id);
            for (uint32_t id : g_extras)
                made.push_back(id);
            std::sort(made.begin(), made.end());
            if (made != g_notedMade)
            {
                game::NoteMadeCharacters(made);
                g_notedMade = std::move(made);
            }
            g_npcs.ParkLost();
            std::vector<std::pair<uint32_t, uint32_t>> lost;
            for (const auto& [ref, copy] : g_npcs.LostCopies())
                lost.emplace_back(ref, copy.base);
            if (lost != g_notedLost)
            {
                game::NoteLostCopies(lost);
                g_notedLost = std::move(lost);
            }
        }
        g_partClock.Done(kPartSaves);
    }

    std::string MessageText(const NVSEMessagingInterface::Message* msg)
    {
        return msg->data ? std::string(static_cast<const char*>(msg->data), strnlen(static_cast<const char*>(msg->data),
            msg->dataLen)) : std::string();
    }

    void OnNVSEMessage(NVSEMessagingInterface::Message* msg)
    {
        switch (msg->type)
        {
        case NVSEMessagingInterface::kMessage_DeferredInit:
#ifdef NVCOOP_LAB
            if (!dev::ApplyTestSavePath())   // test copies' own save folder (TestDocuments), or close
                dev::CloseTestCopy("the test save folder couldn't be applied");
#endif
            g_deferredInitDone = true;
            break;
        case NVSEMessagingInterface::kMessage_PostLoad:

        {
            LOG_INFO("All plugins loaded");
            AddressSpace a = GetAddressSpace();
            LOG_INFO("Address space: %u MB free of %u (4 GB patch: %s)", a.freeMb, a.totalMb, a.large ? "yes" :
                "NO: the game can run out of memory and crash");
            g_warnNoLargeAddress = !a.large;
            const std::pair<const wchar_t*, const char*> kNeeded[] = {{L"jip_nvse.dll", "JIP LN NVSE"},
                {L"kNVSE.dll", "kNVSE"}, {L"RealTimeMenus.dll", "Real Time Menus"}};
            for (const auto& [dll, name] : kNeeded)
                if (GetModuleHandleW(dll))
                    LOG_INFO("Found %ls", dll);
                else
                {
                    LOG_ERROR("%ls is missing: install it (JIP LN NVSE, kNVSE and Real Time Menus are needed for "
                        "co-op)", dll);
                    g_missingPlugins += std::string(g_missingPlugins.empty() ? "" : ", ") + name;
                }
            if (!g_missingPlugins.empty() && g_config.mode != Config::Mode::Off)
                PluginsMissing();
            CheckRealTimeMenus();
            if (g_config.mode != Config::Mode::Off && !game::AddCoopToMainMenu(&HostClicked, &JoinClicked))
                LOG_WARN("Main menu: couldn't add Host Co-op and Join Co-op (another plugin changed it?)");
            g_quests.SetNpcs(g_npcs);
            g_dialogue.Install(g_coop, g_npcs, g_progress, g_standIns, g_quests);
            g_terminals.Install(g_coop, g_progress);
            game::InstallFarCellGuard();
            game::InstallBuiltCells();
            game::InstallFormIdGuard();
            game::KeepFriendsPlacesFromWarp();
            game::InstallFarInteriorGuard();
#ifndef NVCOOP_LAB
            if (g_config.secondWorld)
#endif
                game::InstallSecondWorldGuard();
            game::InstallScenePortalGraphGuard();
            if (game::InstallShotsInTheirOwnWorld())
                LOG_INFO("Shots: they look for what they hit in the area they are in (hooked the game's two searches)");
            game::InstallDisguises();
            game::InstallOnlookers();
            game::InstallFightsInTalks();
            game::InstallNpcTakeGuard();
            game::InstallCopyDoors();
            game::InstallLoadedItemGuard();
            game::InstallFreedFormGuard();
            game::InstallLoadDeleteFix();
            if (!g_containers.InstallItemScreens(g_coop, g_npcs))
                LOG_WARN("Containers: the game's item screens aren't as expected; a companion's may not show what the "
                    "host's holds");
            if (!game::InstallPickpockets(g_coop, g_npcs))
                LOG_WARN("Pickpocket: the game's item screen isn't as expected; the host's people don't react to a friend");
            if (!game::InstallDetectionNearFriends())
                LOG_WARN("Detection: the game's code isn't as expected; NPCs near a friend far away won't notice them");
            if (game::InstallAllyDetectionSkip())
                LOG_INFO("Sneak: other players' characters don't count as seeing you (hooked the sneak meter's teammate check)");
            else
                LOG_WARN("Sneak: the sneak meter's teammate check isn't as expected; other players may show you as detected");
            if (!game::InstallWitnesses())
                LOG_WARN("Witnesses: the game's code isn't as expected; other players count as witnesses of a hidden kill");
            if (!game::InstallShopStock())
                LOG_WARN("Balance: the game's code isn't as expected; shops sell as little as boxes hold");
            if (game::InstallKeptTargets())
                LOG_INFO("Threat: enemies leave a player who is down (hooked the game's pick of a target)");
            else
                LOG_WARN("Threat: the pick of a target isn't as expected; a hostile enemy may go on at a player who is down");
            g_activations.Install(g_coop, g_progress);
            g_sleepWait.Install(g_coop);
            LoadOwnSaves();
            g_coop.SetSaveAge(&SaveAge);
            if (!game::InstallLoadCheck(&MayLoad))
                LOG_WARN("Saves: couldn't hook loading (another plugin changed it?); friends' loads won't wait for the host");
            game::ListenForHits();
            if (!game::InstallHostNpcGuards())
                LOG_WARN("NPCs: the game's code isn't as expected; NPCs the host runs can be hurt or die here alone");
            if (!game::WatchExplosions())
                LOG_WARN("Explosions: couldn't watch them; they won't line up on others' screens");
            if (!game::WatchPlayerCommands())
                LOG_WARN("Scripted: couldn't watch script commands; friends won't follow scripted sequences");
            game::ListenForEnables();
            game::BoatNeeds([](uint8_t player, coop::Pose& at) { return g_coop.PlayerPose(player, at); },
                [](uint32_t companion) { return g_coop.LedBy(companion); });
            if (!game::WatchActivations())
                LOG_WARN("Activations: couldn't watch them; friends' uses of activators stay in their own game");
            if (!game::HookBoxAnswers())
                LOG_WARN("Boxes: couldn't watch them; a friend's answer to a script's box stays in their own game");
            if (!game::HookFriendProgress())
                LOG_WARN("Quests: couldn't watch objects' scripts; what a friend finds alone won't count for quests");
            if (!game::WatchTriggers(g_standIns))
                LOG_WARN("Triggers: couldn't watch them; a scripted attack may go on for a player it should spare");
            if (!game::WatchObjectCommands())
                LOG_WARN("Objects: couldn't watch PlayGroup and SetDestroyed; friends won't see objects scripts change");
            CheckCrashReporter();
            break;
        }
        case NVSEMessagingInterface::kMessage_MainGameLoop:
            FreezeBeat(g_coop.InGame() && g_worldLoaded && !g_loadingSave);
            EveryFrame();
            break;
        case NVSEMessagingInterface::kMessage_PreLoadGame:
        case NVSEMessagingInterface::kMessage_ExitToMainMenu:
            if (msg->type == NVSEMessagingInterface::kMessage_PreLoadGame)
            {
                std::string file = MessageText(msg);
                LOG_INFO("Loading a save: %s", file.c_str());
                CheckCrashReporter();
                WatchLoad(true);
                g_coop.SetCurrentSave(coop::SaveNameOf(file));
                g_loadingName = coop::SaveNameOf(file);
                RestoreLinesOfSave(g_loadingName);
                if (g_coop.GetRole() == coop::Role::Host && g_coop.InGame())
                    g_coop.ShareSave(file, true);
                g_expectedLoad.clear();
                if (g_menuCheck != MenuCheck::Done && !g_coop.DownloadingMods())
                {
                    if (g_menuCheck == MenuCheck::Comparing)
                        g_coop.Stop();
                    g_menuCheck = MenuCheck::Done;
                }
            }
            else
            {
                LOG_INFO("Back to the main menu");
                WatchLoad(false);
                g_partyWatch.Forget();
                if (g_coop.GetRole() != coop::Role::None)
                    g_coop.Stop();
            }
            g_madeBeforeLoad = g_notedMade;
            if (!g_madeBeforeLoad.empty())
                LOG_DEBUG("Made characters before the load:%s", game::DescribeRefs(g_madeBeforeLoad).c_str());
            g_loadingSave = msg->type == NVSEMessagingInterface::kMessage_PreLoadGame;
            g_worldLoaded = false;
            game::ForgetHolds();
            game::ForgetParked();
            game::LetGoOfSecondWorld("a save loads, or back to the main menu");
            game::LetGoOfFarCells();
            game::LetGoOfFarInteriors();
            g_gameOver = false;
            ForgetDowned();
            game::ForgetInventoryGate();
            g_standIns.Forget();
            game::ForgetTriggers();
            game::ForgetGates();
            g_npcs.Forget();
            g_containers.Forget();
            game::ForgetPatients();
            g_doors.Forget();
            g_mines.Forget();
            g_progress.Forget();
            g_partyWatch.Rebaseline(GetTickCount());
            g_quests.Forget();
            game::SearchesLoaded();
            g_companions.Loaded();
            g_objects.Forget();
            g_items.Forget();
#ifdef NVCOOP_LAB
            if (!game::LabOldItemIds())
#endif
                g_coop.ForgetItems();
            g_coop.ForgetMyPlace();
            g_hasTravel = false;
            g_inspector.Forget();
            g_mirror.Stop();
#ifdef NVCOOP_LAB
            if (int seconds = g_loadingSave ? std::exchange(g_labLoadStall, 0) : 0)   // a load that hangs, for a while
            {
                SetUnhandledExceptionFilter([](EXCEPTION_POINTERS*) -> LONG { return EXCEPTION_CONTINUE_SEARCH; });
                LOG_INFO("Lab: this load stands still for %d s, with another crash reporter in front", seconds);
                Sleep(seconds * 1000);
                LOG_INFO("Lab: this load goes on");
            }
#endif
            break;
        case NVSEMessagingInterface::kMessage_SaveGame:
        {
            std::string file = MessageText(msg);
            LOG_INFO("Saved: %s", file.c_str());
            KeepNotesWithSave(coop::SaveNameOf(file));
            g_coop.SetCurrentSave(coop::SaveNameOf(file));
            if (g_coop.GetRole() == coop::Role::Host && g_coop.InGame())
                g_coop.ShareSave(file, false);
            if (g_coop.GetRole() == coop::Role::Friend && g_coop.InGame())
            {
                std::string name = coop::SaveNameOf(file);
                if (!name.empty() && name.compare(0, 8, "Co-op - ") != 0 && !coop::IsAutosave(name))
                {
                    LOG_INFO("Saves: we saved \"%s\"; the host saves for everyone", name.c_str());
                    g_coop.AskHostToSave(name);
                    g_savedForHost = name;
                }
            }
            break;
        }
        case NVSEMessagingInterface::kMessage_PostLoadGame:
            g_loadingSave = false;
            WatchLoad(false);
            if (msg->data)
            {
                LOG_INFO("Save loaded");
                RestoreSearchesOfSave(g_loadingName);
            }
            else
                LOG_WARN("The save didn't load (the game says it failed)");
            OnWorldLoaded();
            break;
        case NVSEMessagingInterface::kMessage_NewGame:
            g_loadingSave = false;
            WatchLoad(false);
            LOG_INFO("New game started");
            OnWorldLoaded();
            break;
        case NVSEMessagingInterface::kMessage_ExitGame:
        case NVSEMessagingInterface::kMessage_ExitGame_Console:
            StopFreezeWatch();
            WatchLoad(false);
            FinishMarks();
            g_coop.Stop();
            g_lab.Stop();
            game::StopVoice();
            Log::Flush();
            break;
        default:
            break;
        }
    }
}

extern "C" {

bool NVSEPlugin_Query(const NVSEInterface* nvse, PluginInfo* info)
{
    info->infoVersion = PluginInfo::kInfoVersion;
    info->name = "NVCoop";
    info->version = NVCOOP_VERSION_NUMBER;

    if (nvse->isEditor)
        return false;

    Log::Open("");
    LOG_INFO(NVCOOP_MOD_NAME " " NVCOOP_MOD_VERSION " (NVCoop %s), " NVCOOP_CREDIT ", modified: not the official mod; starting (xNVSE %08X, game %08X)",
        NVCOOP_VERSION_STRING, nvse->nvseVersion, nvse->runtimeVersion);

    {
        // the lines hold only this PC's time of day; tools/timeline.py puts both PCs' logs on one clock with these
        FILETIME utc, local;
        GetSystemTimeAsFileTime(&utc);
        FileTimeToLocalFileTime(&utc, &local);
        auto ms = [](const FILETIME& f) {
            return static_cast<long long>(((static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime) -
                116444736000000000ull) / 10000);
        };
        LOG_INFO("Clock: this log starts at %lld ms UTC, local time is %lld ms ahead", ms(utc), ms(local) - ms(utc));
    }
    if (nvse->runtimeVersion != RUNTIME_VERSION_1_4_0_525)
    {
        LOG_ERROR("Unsupported game version %08X: needs the Steam version 1.4.0.525", nvse->runtimeVersion);
        return false;
    }
    if (GetPrivateProfileIntA("Coop", "DumpGameCode", 0, (PluginFolder() + "NVCoop.ini").c_str()) == 1 &&
        !DumpGameImage("NVCoop-game-memory.exe"))
        LOG_ERROR("Couldn't save the game's program from memory");
    return true;
}

bool NVSEPlugin_Load(NVSEInterface* nvse)
{
    g_handle = nvse->GetPluginHandle();
    InstallCrashReporter();
    g_config = Config::Load(PluginFolder() + "NVCoop.ini");
#ifdef NVCOOP_LAB
    // A lab build only runs as a test copy: its own Documents (TestDocuments: INIs and saves) and its own
    // AppData (TestAppData, before the game reads plugins.txt), both from plugin load, or it closes.
    if (g_config.testDocuments.empty())
        dev::CloseTestCopy("TestDocuments isn't set in NVCoop.ini");
    if (g_config.testAppData.empty())
        dev::CloseTestCopy("TestAppData isn't set in NVCoop.ini");
    if (!dev::InstallTestDocuments(g_config.testDocuments))
        dev::CloseTestCopy("TestDocuments has no My Games\\FalloutNV\\FalloutPrefs.ini (setup_copies.py copies it)");
    if (!dev::ApplyTestAppData(g_config.testAppData))
        dev::CloseTestCopy("TestAppData couldn't be applied");
    dev::SetTestMute(g_config.testMute);
    if (g_config.testWindow)
        dev::SetNoRealInput();
    dev::SetFocusInput(g_config.focusInput);
#endif
    g_config.LoadPlayer(PlayerSettingsPath());
    if (g_config.fakeLag.On())
        g_coop.GetSession().SetFakeLag(g_config.fakeLag);
    g_ourMode = coop::ModeFromSwitches(g_config.coopBalanced, g_config.friendlyFire);
    LOG_INFO("Mode: %s (the MCM page's settings)", coop::Describe(g_ourMode).c_str());
    for (const std::string& patch : g_config.patches)
        LOG_INFO("Patch: %s read (co-op settings asked %d, Hardcore asked %d)", patch.c_str(),
            g_config.askMode ? 1 : 0, g_config.askHardcore ? 1 : 0);
    if (g_config.allowSecondCopy)
        AllowSecondCopy(g_config.secondCopyWaits);
    const bool wantsBorderless = g_config.borderless;   // the lab's test window is always borderless
#ifdef NVCOOP_LAB
    if (g_config.testWindow)
    {
        dev::InstallTestWindow(g_config.testWindowPlace);
        g_config.borderless = true;   // never real full screen; KeepTestWindowAside has the window's place
    }
#endif
    if (g_config.borderless)
        display::Install();
#ifdef NVCOOP_LAB
    video_textures::PretendCard(g_config.testVideoMemoryMb);
    if (g_config.testVideoWatch)
        dev::WatchVideoMemory();
#endif
    game::InstallDeviceBack();
    if (g_config.videoTextures != coop::VideoTextures::Off)
        video_textures::Install(g_config.videoTextures, wantsBorderless);
    if (g_config.blockDiscordOverlay)
        BlockCrashingDlls();
    if (!game::Init(nvse))
        return false;

    auto* messaging = static_cast<NVSEMessagingInterface*>(nvse->QueryInterface(kInterface_Messaging));
    if (!messaging || !messaging->RegisterListener(g_handle, "NVSE", OnNVSEMessage))
    {
        LOG_ERROR("Couldn't listen for xNVSE messages");
        return false;
    }

    dev::RegisterCommands(nvse, &g_inspector, &g_mirror);
    if (g_config.labChannel)
    {
#ifdef NVCOOP_LAB
        std::string pipe = "\\\\.\\pipe\\" + g_config.labPipe;
#else
        std::string pipe = "\\\\.\\pipe\\NVCoopLab";
#endif
        if (g_lab.Start(std::wstring(pipe.begin(), pipe.end())))
            LOG_INFO("Lab channel open (%s): tools on this PC, for this Windows user only, can run console lines "
                "in the game", pipe.c_str());
    }
    StartMarkKey();
    LOG_INFO("Hello from NVCoop! Plugin loaded");
    return true;
}

}
