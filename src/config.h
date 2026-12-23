// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/video_room.h"
#include "net/fake_lag.h"

#include <cstdint>
#include <string>
#include <vector>

struct Config
{
    enum class Mode { Off, Menu, Host, Join, Auto } mode = Mode::Menu;
    std::string address = "127.0.0.1";
    uint16_t port = 27960;
    std::string name = "Player";
    std::vector<std::string> hostQuestMods;
    bool allowSecondCopy = false;
    bool secondCopyWaits = false;
    bool blockDiscordOverlay = true;
    bool borderless = true;
    coop::VideoTextures videoTextures = coop::VideoTextures::Auto;
    bool desyncNotices = true;
    int fieldOfView = 0;
    bool friendMarkers = true;
    bool friendHealth = true;
    bool talkLog = true;
    int talkLogSize = 65;
    int talkLogPlace = 0;
    int talkLogX = 2, talkLogY = 25;
    int talkLogWidth = 600;
    int talkLogAlign = 0;
    bool talkLogPreview = false;
    int talkLogLines = 4;
    int talkLogSeconds = 15;
    int talkLogGap = 6;
    int talkLogRange = 1500;
    bool talkLogDividers = true;
    int talkLogStyle = 1;
    bool talkLogHudColor = true;
    int talkLogRed = 255, talkLogGreen = 255, talkLogBlue = 255;
    bool eventFeed = true;
    bool chatHistory = true;
    bool chatPopup = true;
    int feedX = 98;
    int feedY = 45;
    int feedWidth = 500;
    int feedAlign = 1;
    int feedSize = 65;
    int feedGap = 6;
    int feedStyle = 1;
    bool feedDividers = true;
    bool feedPreview = false;
    int feedSeconds = 8;
    bool coopBalanced = false;
    bool friendlyFire = false;
    bool farAreas = true;
    bool askMode = true;
    bool askHardcore = true;
    std::vector<std::string> patches;
    bool showAddress = false;
    bool syncRadio = true;
    bool chat = true;
    int chatKey = 21;
    bool chatSpeech = true;
    int chatSpeechVolume = 80;
    int voice = 0;
    int voiceVariant = 0;
    int voicePitch = 0;
    int voiceSpeed = 0;
    int voiceEffect = 0;
    bool voiceChat = true;
    int voiceChatKey = 48;
    int voiceChatMode = 0;
    int voiceChatVolume = 100;
    bool pings = true;
    int pingKey = 34;
    int pingSound = 1;
    int pingIcons = 1;
    bool marks = true;
    int markKey = 66;   // F8
    bool video = false, videoAsked = false;   // the game's window with the marks: asked once, off until then
    bool mouths = true;
    bool skipDlcPopups = true;
    bool farCells = true;
    int secondWorld = 3;   // SecondOutdoorArea: 0 off, 1 Freeside and the Strip, 2 the outdoor worlds that need nothing more, 3 all
    bool labChannel = false;
#ifdef NVCOOP_LAB
    std::string labPipe = "NVCoopLab";
    bool testWindow = false;
    bool testVideoWatch = false;   // list what keeps a lost graphics device from its reset
    int testVideoMemoryMb = 0;   // act as on a graphics card this small
    bool focusInput = false;   // keyboard / mouse only while this game is in front (two copies on one PC)
    bool testMute = false;   // mute this game in the Windows mixer (test copies)
    std::string testDocuments;   // test copies' own Documents folder (My Games, saves)
    std::string testAppData;   // test copies' own AppData (plugins.txt) when run without MO2
    int testWindowPlace = 0;   // 0 corner (background), 1 left half, 2 right half (in front, visible)
#endif
    net::FakeLag fakeLag;
    bool lanCoop = false;
    bool ipHosting = false;
    std::string joinAddress;
    uint16_t joinPort = 0;
    bool autoApproveJoins = false;

    static Config Load(const std::string& iniPath);
    void LoadPlayer(const std::string& path);
    void SaveVideo(const std::string& path, bool on);   // the answer to the question
    void WriteSwitches(const std::string& path) const;
    void EndTalkLogPreview(const std::string& path);
    void EndFeedPreview(const std::string& path);
};
