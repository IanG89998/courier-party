// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Taken from Sufficingpit29's test hooks (https://github.com/Sufficingpit29/NewVegasCoop, branch pr7-lab) and changed here.
// See test_documents.cpp.

#pragma once

#include <string>

namespace dev
{
    // TestDocuments=<folder> (empty = off): the game's Documents folder becomes <folder> from plugin load, so
    // My Games\FalloutNV (INIs, RendererInfo.txt, saves) is never the real one. Call at plugin load, after
    // ApplyTestAppData. False if <folder>\My Games\FalloutNV has no FalloutPrefs.ini (the game would quit to its launcher).
    bool InstallTestDocuments(const std::string& folder);
    // after start-up (DeferredInit): point the game's save folder at <folder>\My Games\FalloutNV\ ; true if done
    bool ApplyTestSavePath();
    // TestAppData=<folder> (empty = off): the game's AppData\Local\FalloutNV (plugins.txt, load order) becomes
    // <folder>\FalloutNV\ ; for test copies that run without Mod Organizer. Call at plugin load.
    bool ApplyTestAppData(const std::string& folder);
    // the Documents folder in use (the test one if set)
    std::string DocumentsFolder();
    // Test copies must never touch the real saves: logs why and ends this game at once. Lab builds call it when
    // TestDocuments or TestAppData is missing or can't be applied.
    [[noreturn]] void CloseTestCopy(const char* why);
}
