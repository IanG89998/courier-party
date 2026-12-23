// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/body_swap_guard.h"

#include "game/addresses.h"
#include "game/claims.h"
#include "game/internal.h"
#include "log.h"

#include <atomic>
#include <cstdint>

#include <windows.h>

// The first object that uses a model gets the model itself, and later ones get copies of it, made on the game's own
// thread (BackgroundCloneThread). When the main thread puts that first object in the world
// (bhkWorld::AddObjectsAndMoveController), it moves the collision object to another node and gives it another kind of
// physics body (bhkRigidBodyT): it takes the body off, takes the Havok body out of it, and puts the new one on. Nothing
// kept the two apart, so a copy made just then read a body with nothing in it (a crash at FalloutNV.exe+88F2F9), or could
// get no collision at all. Here the two wait for each other, for the same model only. No wait is longer than kLongestWait,
// after which it goes on as the game would, so that two threads can't stop each other for good.
namespace game
{
    namespace
    {
        constexpr DWORD kLongestWait = 2000;   // ms
        using AddFn = bool(__thiscall*)(void* world, void* child, void* model);
        using CloneFn = void*(__thiscall*)(void* object, void* process);
        AddFn g_addModel = nullptr;   // the game's own
        CloneFn g_cloneModel = nullptr;
        std::atomic<uint32_t> g_added{0}, g_copied{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_moved{0}, g_met{0};
        thread_local char* t_copied = nullptr;   // the model this thread copies now
        constexpr uint32_t kNodeCollision = 0x1C;   // NiAVObject's collision object

        void* CollisionOf(void* model) { return *reinterpret_cast<void**>(static_cast<char*>(model) + kNodeCollision); }
#endif

        Claims g_claims(kLongestWait);   // the models being copied or put in the world now

        void* Wanted(void* model)
        {
#ifdef NVCOOP_LAB
            if (g_off)
                return nullptr;
#endif
            return model;
        }

        bool __fastcall Add(void* world, void*, void* child, void* model)
        {
            Claims::Hold hold(g_claims, Wanted(model));
            ++g_added;
#ifdef NVCOOP_LAB
            bool none = model && !CollisionOf(model), added = g_addModel(world, child, model);
            if (none && CollisionOf(model))   // moved to the model's own node: this is where the body is swapped
            {
                ++g_moved;
                g_met += hold.Waited();
            }
            return added;
#else
            return g_addModel(world, child, model);
#endif
        }

        void* __fastcall Clone(void* object, void*, void* process)
        {
            Claims::Hold hold(g_claims, Wanted(object));
            ++g_copied;
#ifdef NVCOOP_LAB
            char* before = t_copied;
            t_copied = static_cast<char*>(object);
            void* copy = g_cloneModel(object, process);
            t_copied = before;
            return copy;
#else
            return g_cloneModel(object, process);
#endif
        }
    }

    void GuardBodySwaps()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kAddStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0};
        static const uint8_t kCloneStart[] = {0x53, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x10};
        HookStart(addr::kAddObjectsAndMove, kAddStart, sizeof(kAddStart), reinterpret_cast<const void*>(&Add),
            g_addModel);
        HookStart(addr::kNiObjectClone, kCloneStart, sizeof(kCloneStart), reinterpret_cast<const void*>(&Clone),
            g_cloneModel);
        if (g_addModel && g_cloneModel)
            LOG_INFO("Models: a model isn't copied while the game changes its physics body");
        else
            LOG_WARN("Models: the game's code that copies models isn't as expected, so a loading screen can still crash "
                "(%d %d)", g_addModel != nullptr, g_cloneModel != nullptr);
    }

#ifdef NVCOOP_LAB
    namespace
    {
        using BodyCloneFn = void*(__thiscall*)(char* body, void* process);
        BodyCloneFn g_cloneBody = nullptr;
        std::atomic<int> g_slow{0};
        std::atomic<uint32_t> g_slowed{0}, g_empty{0};
        std::atomic<char*> g_seen[4096];

        void* __fastcall CloneBody(char* body, void*, void* process)   // bhkRigidBody::CreateClone
        {
            // one that would be swapped: a plain body on a node below the model's own
            constexpr uintptr_t kPlainBody = 0x010301B4;   // bhkRigidBody's table
            int ms = g_slow;
            char* model = t_copied;
            if (ms && model && *reinterpret_cast<uintptr_t*>(body) == kPlainBody && !CollisionOf(model) &&
                g_seen[(reinterpret_cast<uintptr_t>(model) >> 4) % 4096].exchange(model) != model)
            {
                ++g_slowed;
                Sleep(ms);
            }
            if (!*reinterpret_cast<void**>(body + layout::kHavokObject))
            {
                ++g_empty;
                LOG_ERROR("Models: a copy finds nothing in body %p", body);
            }
            return g_cloneBody(body, process);
        }
    }

    void LabBodySwapGuard(bool on) { g_off = !on; }

    void LabBodySwapSlow(int ms)
    {
        static const uint8_t kStart[] = {0x6A, 0xFF, 0x68, 0xA7, 0x24, 0xF3, 0x00};
        if (!g_cloneBody)
            HookStart(addr::kBodyCreateClone, kStart, sizeof(kStart), reinterpret_cast<const void*>(&CloneBody),
                g_cloneBody);
        for (auto& seen : g_seen)
            seen = nullptr;
        g_slow = ms;
    }

    std::string LabBodySwaps()
    {
        return "swapguard=" + std::to_string(g_addModel && g_cloneModel && !g_off) + " added=" + std::to_string(g_added.load()) +
            " copied=" + std::to_string(g_copied.load()) + " moved=" + std::to_string(g_moved.load()) + " met=" + std::to_string(g_met.load()) + " slowed=" + std::to_string(g_slowed.load()) + " waited=" +
            std::to_string(g_claims.waited.load()) + " gaveup=" + std::to_string(g_claims.gaveUp.load()) + " empty=" +
            std::to_string(g_empty.load());
    }
#endif
}
