// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/light_queue_guard.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

// Objects that moved wait in a list of the scene for new light. The game works through it once a frame and empties it, all
// while it holds the list's lock. If the list had the last reference to an object, the object is deleted there, and its
// physics body with it, which needs the physics engine's lock for references. The physics step takes the two the other way
// round: it holds its own lock as it puts an object in the list. Each then waits for the other, and the game stands still
// for good (a friend arriving at Hoover Dam, 2026-12-22). SetPortalGraph empties the same lists under the same lock.
// Now the objects are held on to as the lists are emptied, and let go once the game's function is done with its locks.
namespace game
{
    namespace
    {
        struct Item { Item* next; Item* previous; void* object; };
        struct List { Item* first; Item* last; uint32_t count; };
        using RemoveAllFn = void(__thiscall*)(List* list);
        using ProcessFn = void(__thiscall*)(void* scene);
        using SetGraphFn = void(__thiscall*)(void* scene, void* graph);
        ProcessFn g_process = nullptr;    // the game's own
        SetGraphFn g_setGraph = nullptr;  // the game's own
        std::mutex g_guard;
        std::vector<void*> g_held;
        std::atomic<uint32_t> g_last{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false}, g_clash{false};
        std::atomic<uint32_t> g_emptied{0}, g_clashes{0};
#endif

        volatile LONG* References(void* object)
        {
            return reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(object) + 4);
        }

        void __fastcall RemoveAll(List* list, void*)
        {
#ifdef NVCOOP_LAB
            g_emptied += list->first != nullptr;
            if (!g_off)
#endif
            {
                std::lock_guard<std::mutex> lock(g_guard);
                for (Item* i = list->first; i; i = i->next)
                    if (i->object)
                    {
                        InterlockedIncrement(References(i->object));
                        g_held.push_back(i->object);
                    }
            }
            reinterpret_cast<RemoveAllFn>(addr::kLightListRemoveAll)(list);
        }

        void LetGo()
        {
            std::vector<void*> held;
            {
                std::lock_guard<std::mutex> lock(g_guard);
                held.swap(g_held);
            }
            for (void* object : held)
                if (InterlockedDecrement(References(object)) == 0)
                {
                    uint32_t n = ++g_last;
                    if (n == 1 || n % 1000 == 0)
                        LOG_INFO("Lights: an object that waited for new light was deleted after its list was free again, not "
                            "before (%u so far)", n);
                    using DeleteFn = void(__thiscall*)(void*);
                    reinterpret_cast<DeleteFn>((*static_cast<void***>(object))[1])(object);
                }
        }

        void __fastcall Process(void* scene, void*)
        {
            g_process(scene);
            LetGo();
        }

        void __fastcall SetGraph(void* scene, void*, void* graph)
        {
            g_setGraph(scene, graph);
            LetGo();
        }

        bool CallsRemoveAll(uintptr_t site)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(site) + 1, 4);
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == addr::kLightListRemoveAll;
        }
    }

    void GuardLightQueue()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        for (uintptr_t site : addr::kLightListRemoveAllCalls)
            if (!CallsRemoveAll(site))
                return LOG_WARN("Lights: the game's code at %08X isn't as expected; left alone, so the game can still stand "
                    "still as it lights moved objects", static_cast<uint32_t>(site));
        constexpr uint8_t kProcessStart[] = {0x6A, 0xFF, 0x68, 0x50, 0x7A, 0xF2, 0x00};
        constexpr uint8_t kSetGraphStart[] = {0x83, 0xEC, 0x18, 0x55, 0x56};
        HookStart(addr::kProcessQueuedLights, kProcessStart, sizeof(kProcessStart), reinterpret_cast<const void*>(&Process), g_process);
        HookStart(addr::kSetPortalGraph, kSetGraphStart, sizeof(kSetGraphStart), reinterpret_cast<const void*>(&SetGraph), g_setGraph);
        if (!g_process || !g_setGraph)   // without either, what is held on to would be let go late or never
            return LOG_WARN("Lights: the game's code isn't as expected (%08X %s, %08X %s); left alone, so the game can still "
                "stand still as it lights moved objects", static_cast<uint32_t>(addr::kProcessQueuedLights),
                g_process ? "is" : "is not", static_cast<uint32_t>(addr::kSetPortalGraph), g_setGraph ? "is" : "is not");
        int hooked = 0;
        for (uintptr_t site : addr::kLightListRemoveAllCalls)
            hooked += HookCall(site, reinterpret_cast<const void*>(&RemoveAll)) != 0;
        LOG_INFO("Lights: objects that waited for new light are let go after their list's lock (%d of %d places)", hooked,
            static_cast<int>(std::size(addr::kLightListRemoveAllCalls)));
    }

#ifdef NVCOOP_LAB
    void LabLightQueueGuard(bool on) { g_off = !on; }

    void LabLightQueueClash(bool on)
    {
        if (g_clash.exchange(on) || !on)
            return;
        CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD
        {
            while (g_clash)
            {
                // as hkReferencedObject::removeReference, then TaskQueueInterface::QueueObjectUpdate, in the physics step
                if (auto* physics = *reinterpret_cast<uint8_t**>(addr::kPhysicsReferenceLock))
                {
                    auto* section = reinterpret_cast<CRITICAL_SECTION*>(physics + 0x18);
                    void* list = reinterpret_cast<void*>(addr::kLightListLock);
                    EnterCriticalSection(section);
                    reinterpret_cast<void(__thiscall*)(void*, const char*)>(addr::kSpinLockLock)(list, nullptr);
                    reinterpret_cast<void(__thiscall*)(void*)>(addr::kSpinLockUnlock)(list);
                    LeaveCriticalSection(section);
                    ++g_clashes;
                }
                SwitchToThread();
            }
            return 0;
        }, nullptr, 0, nullptr));
    }

    std::string LabLightQueue()
    {
        return "lightqueue=" + std::to_string(g_process && g_setGraph && !g_off) + " emptied="
            + std::to_string(g_emptied.load()) + " last=" + std::to_string(g_last.load()) + " clashes="
            + std::to_string(g_clashes.load());
    }
#endif
}
