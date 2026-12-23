// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/purge_guard.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <thread>

// When the game's own memory runs out, the main thread lets go of the textures nothing uses (TES::CleanUpUnusedTextures
// from MemoryManager::ProcessMemoryProblem). Deleting one takes the lock of the objects' extra data (NiObjectNET). If
// the memory ran out while a texture was being made, the main thread has the renderer's lock at that moment. The thread
// that draws the loading screen takes the same two the other way round (LoadingMenu::ShowChanges), so the two can wait
// for each other for good: three freezes in 163 minutes of the breaker's play on 2026-12-22, with over 1.6 GB free.
// The loading screen only tries for the extra data's lock and leaves the picture out if it doesn't get it. Here the same:
// the lock is taken first, and if the other thread keeps it, the textures stay until next time. The game then goes on to
// its other ways to free memory, and to memory from Windows.
namespace game
{
    namespace
    {
        using CleanUp = void(__thiscall*)(void* tes, bool all);
        CleanUp g_cleanUp = nullptr;
        constexpr DWORD kWaitMs = 20;   // a picture of the loading screen may just be finishing
        std::atomic<uint32_t> g_left{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_asked{0};
#endif

        CRITICAL_SECTION* ExtraDataLock() { return reinterpret_cast<CRITICAL_SECTION*>(addr::kExtraDataLock); }

        bool TakeExtraDataLock()
        {
            for (DWORD from = GetTickCount();;)
            {
                if (TryEnterCriticalSection(ExtraDataLock()))
                    return true;
                if (GetTickCount() - from >= kWaitMs)
                    return false;
                Sleep(1);
            }
        }

        void __fastcall CleanUpTextures(void* tes, void*, bool all)
        {
#ifdef NVCOOP_LAB
            ++g_asked;
            if (g_off)
                return g_cleanUp(tes, all);
#endif
            if (!TakeExtraDataLock())
            {
                if (++g_left == 1)
                    LOG_INFO("Textures: unused ones kept for now, a loading screen is being drawn");
                return;
            }
            g_cleanUp(tes, all);
            LeaveCriticalSection(ExtraDataLock());
        }
    }

    void GuardTexturePurge()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        // push ebp; mov ebp, esp; push ecx; mov [ebp-4], ecx
        constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};
        HookStart(addr::kCleanUpTextures, kStart, sizeof(kStart),
            reinterpret_cast<const void*>(&CleanUpTextures), g_cleanUp);
        if (g_cleanUp)
            LOG_INFO("Textures: letting go of unused ones doesn't wait for a loading screen (%08X)",
                static_cast<uint32_t>(addr::kCleanUpTextures));
        else
            LOG_WARN("Textures: the game's code isn't as expected at %08X; left alone, so it can still freeze during a "
                "loading screen", static_cast<uint32_t>(addr::kCleanUpTextures));
    }

    bool TexturePurgeGuarded()
    {
        const auto* code = reinterpret_cast<const uint8_t*>(addr::kCleanUpTextures);
        return g_cleanUp && code[0] == 0xE9 &&
            addr::kCleanUpTextures + 5 + *reinterpret_cast<const int32_t*>(code + 1) == reinterpret_cast<uintptr_t>(&CleanUpTextures);
    }

#ifdef NVCOOP_LAB
    void LabPurgeGuard(bool fixed) { g_off = !fixed; }

    std::string LabPurges()
    {
        return "purgeguard=" + std::to_string(g_cleanUp && !g_off ? 1 : 0) + " asked=" + std::to_string(g_asked.load()) +
            " left=" + std::to_string(g_left.load());
    }

    std::string LabPurgeClash()
    {
        auto* renderer = *reinterpret_cast<uint8_t**>(addr::kRenderer);
        void* tes = *reinterpret_cast<void**>(layout::kTesSingleton);
        if (!renderer || !tes)
            return "not in a game";
        auto* drawing = reinterpret_cast<CRITICAL_SECTION*>(renderer + addr::kRendererLock);
        std::atomic<bool> ready{false};
        EnterCriticalSection(drawing);   // the main thread is making a texture
        std::thread screen([&]
        {
            EnterCriticalSection(ExtraDataLock());
            ready = true;
            EnterCriticalSection(drawing);   // waits until the main thread is done
            LeaveCriticalSection(drawing);
            LeaveCriticalSection(ExtraDataLock());
        });
        while (!ready)
            Sleep(0);
        reinterpret_cast<void(__thiscall*)(void*, bool)>(addr::kCleanUpTextures)(tes, true);
        LeaveCriticalSection(drawing);
        screen.join();
        return LabPurges();
    }
#endif
}
