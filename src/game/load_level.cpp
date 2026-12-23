// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/load_level.h"

#include "game/addresses.h"
#include "game/hook_code.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

// The game keeps one of four AI processes for an NPC, from high (beside the player) to low (far away), and each writes
// different fields when the NPC is saved. MobileObject::LoadGame reads which one it was, switches the NPC to it, reads the
// reference's own part, and then lets the process read the rest. In a Breaker run a Super Mutant saved with the low one
// had the high one by the time of that last step: it read fields that weren't there, lost its place, and the game
// crashed on a package it couldn't make (FalloutNV.exe+4C6862). So the switch is made again if it didn't hold.
namespace game
{
    namespace
    {
        constexpr int kNoProcess = -1;
        constexpr uint32_t kToldAtMost = 20;
        using ChangeFn = bool(__thiscall*)(TESObjectREFR*, int);
        using LoadRefFn = void(__thiscall*)(TESObjectREFR*, void*);

        ChangeFn g_change = nullptr;
        LoadRefFn g_loadRef = nullptr;
        std::atomic<uint32_t> g_loads{0}, g_wrong{0};
        std::atomic<bool> g_on{true};

        struct Loading { TESObjectREFR* ref = nullptr; int before = kNoProcess, saved = kNoProcess, switched = kNoProcess; };
        thread_local Loading t_loading;

        int LevelOf(TESObjectREFR* ref)
        {
            const BaseProcess* process = static_cast<Actor*>(ref)->baseProcess;
            return process ? static_cast<int>(process->processLevel) : kNoProcess;
        }

        bool __fastcall ChangeHook(TESObjectREFR* ref, void*, int level)
        {
            Loading now{ref, LevelOf(ref), level, level};
            t_loading = now;
            bool changed = g_change(ref, level);
            now.switched = LevelOf(ref);
            t_loading = now;
            return changed;
        }

        void __fastcall LoadRefHook(TESObjectREFR* ref, void*, void* buffer)
        {
            const Loading was = t_loading;
            g_loadRef(ref, buffer);
            t_loading = {};
            if (was.ref != ref)
                return;
            ++g_loads;
            const int level = LevelOf(ref);
            if (level == was.saved)
                return;
            const uint32_t n = ++g_wrong;
            if (g_on)
                g_change(ref, was.saved);
            if (n <= kToldAtMost)
                LOG_WARN("Load: %08X was saved with AI level %d, but had %d before its data was read (%d at first, %d after "
                    "the switch); %s%s", ref->refID, was.saved, level, was.before, was.switched, !g_on ? "left so" :
                    LevelOf(ref) == was.saved ? "switched again" : "it can't be switched",
                    n == kToldAtMost ? "; not told again" : "");
        }

        // the one call to `target` in MobileObject::LoadGame
        uintptr_t CallIn(uintptr_t target)
        {
            uintptr_t found = 0;
            for (uintptr_t at = addr::kMobileLoadGame; at + 5 <= addr::kMobileLoadGameEnd; ++at)
            {
                const auto* p = reinterpret_cast<const uint8_t*>(at);
                int32_t rel;
                std::memcpy(&rel, p + 1, 4);
                if (p[0] != 0xE8 || at + 5 + rel != target)
                    continue;
                if (found)
                    return 0;
                found = at;
            }
            return found;
        }

#ifdef NVCOOP_LAB
        // who gives an NPC the high process while its data is being read
        using RaiseFn = bool(__thiscall*)(TESObjectREFR*);
        RaiseFn g_raise = nullptr;

        bool __fastcall RaiseHook(TESObjectREFR* ref, void*)
        {
            if (t_loading.ref == ref && t_loading.saved != 0)   // 0: the switch to the saved one itself
            {
                void* from[12] = {};
                const int n = CaptureStackBackTrace(1, 12, from, nullptr);
                std::string text;
                for (int i = 0; i < n; ++i)
                {
                    char one[16];
                    std::snprintf(one, sizeof(one), " %08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(from[i])));
                    text += one;
                }
                LOG_WARN("Load: %08X (saved with AI level %d) is given the high one while it is read, by%s", ref->refID,
                    t_loading.saved, text.c_str());
            }
            return g_raise(ref);
        }

        void WatchRaises()
        {
            constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
            const bool put = HookStart(addr::kActorMoveToHigh, kStart, sizeof(kStart), reinterpret_cast<const void*>(&RaiseHook),
                g_raise);
            LOG_INFO("Load: an NPC that is given the high AI while it is read is %s", put ? "told" : "NOT told");
        }
#endif
    }

    void KeepLoadLevel()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        const uintptr_t change = CallIn(addr::kMobileChangeLevel), load = CallIn(addr::kRefLoadGame);
        if (!change || !load || change > load)
        {
            LOG_WARN("Load: the game's reading of a saved NPC isn't as expected (%08X, %08X; another plugin?); left alone",
                static_cast<unsigned>(change), static_cast<unsigned>(load));
            return;
        }
        HookCall(load, reinterpret_cast<const void*>(&LoadRefHook), g_loadRef);
        HookCall(change, reinterpret_cast<const void*>(&ChangeHook), g_change);
        LOG_INFO("Load: a saved NPC's data is read with the kind of AI it was saved with (at %08X, %08X)",
            static_cast<unsigned>(change), static_cast<unsigned>(load));
#ifdef NVCOOP_LAB
        WatchRaises();
#endif
    }

#ifdef NVCOOP_LAB
    void LabLoadLevel(bool on) { g_on = on; }

    std::string LabLoadLevels()
    {
        return "loadlevel " + std::string(g_on ? "on" : "off") + " loads=" + std::to_string(g_loads.load()) + " wrong=" +
            std::to_string(g_wrong.load());
    }
#endif
}
