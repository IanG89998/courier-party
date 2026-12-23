// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/script_guard.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstring>

// When an object's saved script data is loaded (ScriptLocals::LoadGame), the game goes through the object's script
// once to note its blocks. It does that on its loading thread with the script runner the main thread runs every script
// with. ScriptRunManager::Run has a lock for that runner; ScriptRunManager::InitActionList only looks whether the
// runner is busy. A script that starts just after that look and ends just after ScriptRunner::InitActionList's own look
// leaves that one asking for the name of no script (FalloutNV.exe+1E11DC, on a campfire and on a cactus). The other way
// round, the main thread finds the runner taken and skips a script.
// So the loading thread gets a runner of its own, as the game itself does when it sees the shared one busy: the script
// is gone through as before, nothing is skipped.
namespace game
{
    namespace
    {
        constexpr uint32_t kRunnerBytes = 0xA4;
        constexpr uint32_t kRunnerScript = 0x14;   // the script it is running, or none

        using RunnerConstructor = void*(__thiscall*)(void* runner);
        using RunnerInit = bool(__thiscall*)(void* runner, void* script, void* owner, void* locals);
        using ManagerInit = bool(__thiscall*)(void* manager, void* script, void* owner, void* locals);

        DWORD g_main = 0;
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_loading{0}, g_loadingNew{0}, g_busyBefore{0}, g_busyAfter{0}, g_onMain{0}, g_onMainNew{0};

        bool SharedBusy(void* manager)
        {
            auto* runner = *static_cast<uint8_t* volatile*>(manager);
            return runner && *reinterpret_cast<void* volatile*>(runner + kRunnerScript);
        }
#endif

        bool OwnRunner(void* script, void* owner, void* locals)
        {
            alignas(8) uint8_t runner[kRunnerBytes];   // the game's has no destructor
            reinterpret_cast<RunnerConstructor>(addr::kScriptRunnerConstructor)(runner);
            reinterpret_cast<RunnerInit>(addr::kScriptRunnerInitActionList)(runner, script, owner, locals);
            return true;   // as the game's
        }

        bool Init(void* manager, void* script, void* owner, void* locals, bool saved)
        {
#ifdef NVCOOP_LAB
            bool loading = GetCurrentThreadId() != g_main;
            ++(!loading ? (saved ? g_onMain : g_onMainNew) : saved ? g_loading : g_loadingNew);
            if (loading && SharedBusy(manager))
                ++g_busyBefore;
            bool done = g_off ? reinterpret_cast<ManagerInit>(addr::kScriptManagerInitActionList)(manager, script, owner, locals) : OwnRunner(script, owner, locals);
            if (loading && SharedBusy(manager))
                ++g_busyAfter;
            return done;
#else
            (void)manager;
            (void)saved;
            return OwnRunner(script, owner, locals);
#endif
        }

        bool __fastcall InitSaved(void* manager, void*, void* script, void* owner, void* locals)
        {
            return Init(manager, script, owner, locals, true);
        }

        bool __fastcall InitFresh(void* manager, void*, void* script, void* owner, void* locals)
        {
            return Init(manager, script, owner, locals, false);
        }

        bool CallsInit(uintptr_t site)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(site) + 1, sizeof(rel));
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == addr::kScriptManagerInitActionList;
        }
    }

    void GuardLoadedScripts()
    {
        if (g_main)
            return;
        g_main = GetCurrentThreadId();
        uintptr_t saved = CallsInit(addr::kLoadGameInitActionList) ? addr::kLoadGameInitActionList : 0;
        uintptr_t fresh = 0;
        for (uintptr_t at = addr::kScriptInitActionList; at + 5 <= addr::kScriptRun && !fresh; ++at)
            if (CallsInit(at))
                fresh = at;
        if (!saved || !fresh)
        {
            LOG_WARN("Scripts: the game's code isn't as expected (%08X, %08X); left alone, so loading an object with a "
                "script can still, rarely, crash the game", static_cast<uint32_t>(saved), static_cast<uint32_t>(fresh));
            return;
        }
        bool both = HookCall(saved, reinterpret_cast<const void*>(&InitSaved)) != 0;
        both = HookCall(fresh, reinterpret_cast<const void*>(&InitFresh)) != 0 && both;
        if (both)
            LOG_INFO("Scripts: objects' scripts loaded in the background no longer share the main thread's script runner "
                "(%08X, %08X)", static_cast<uint32_t>(saved), static_cast<uint32_t>(fresh));
        else
            LOG_WARN("Scripts: couldn't change the game's code at %08X or %08X", static_cast<uint32_t>(saved),
                static_cast<uint32_t>(fresh));
    }

#ifdef NVCOOP_LAB
    void LabLoadedScriptsGuard(bool on) { g_off = !on; }

    std::string LabLoadedScripts()
    {
        return "guard=" + std::to_string(g_off ? 0 : 1) + " loading=" + std::to_string(g_loading.load()) +
            " loadingnew=" + std::to_string(g_loadingNew.load()) + " busybefore=" + std::to_string(g_busyBefore.load()) + " busyafter=" + std::to_string(g_busyAfter.load()) +
            " onmain=" + std::to_string(g_onMain.load()) + " onmainnew=" + std::to_string(g_onMainNew.load());
    }
#endif
}
