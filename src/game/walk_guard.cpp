// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/walk_guard.h"

#include "game/addresses.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>
#include <cstdio>

// An NPC's walk is kept twice: its mover (ActorMover) has the path, and the path handler that walks it has the same
// path. The game empties the handler of a dead NPC and expects no more steps. Three times a friend's game took the next
// step with a handler already emptied, just after the mod had brought back a creature that a save load left dead:
// ActorMover::EndOfCurrentPathCheck reads the handler's path without asking whether there is one (FalloutNV.exe+4DDCA).
// How the mover came to have a path by then isn't known. Here such a walk ends as one that has arrived: the game's own
// DoStopMoving clears both at the next step, and the NPC's AI asks for a new path when it wants one.
namespace game
{
    namespace
    {
        using EndCheckFn = int(__thiscall*)(void* mover);
        EndCheckFn g_endCheck = nullptr;   // the game's own
        std::atomic<uint32_t> g_ended{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        template <class T>
        T& At(void* object, uint32_t offset)
        {
            return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
        }

        std::string Text(void* mover)
        {
            void* handler = At<void*>(mover, mover::kPathHandler);
            char out[128];
            std::snprintf(out, sizeof(out), "path=%d handler=%d handlerpath=%d behind=%d ahead=%d state=%u",
                At<void*>(mover, mover::kPath) != nullptr, handler != nullptr,
                handler && At<void*>(handler, mover::kHandlerPath), At<int16_t>(mover, mover::kNodeBehind),
                At<int16_t>(mover, mover::kNodeAhead), At<uint32_t>(mover, mover::kMoveState));
            return out;
        }

        // on the game's AI threads too
        int __fastcall EndCheck(void* mover, void*)
        {
            void* handler = At<void*>(mover, mover::kPathHandler);
            bool lost = At<int16_t>(mover, mover::kNodeAhead) != 0 && handler && !At<void*>(handler, mover::kHandlerPath);
#ifdef NVCOOP_LAB
            lost = lost && !g_off;
#endif
            if (!lost)
                return g_endCheck(mover);
            uint32_t n = ++g_ended;
            if (n <= 20 || n % 1000 == 0)
            {
                auto* actor = At<TESObjectREFR*>(mover, mover::kActor);
                LOG_INFO("Walks: %08X had a path but nothing to walk it with; that walk is ended, or the game would have "
                    "crashed (%s; %u so far)", actor ? actor->refID : 0, Text(mover).c_str(), n);
            }
            At<int16_t>(mover, mover::kNodeBehind) = At<int16_t>(mover, mover::kNodeAhead);   // as the game does on arrival
            reinterpret_cast<void(__thiscall*)(void*)>(mover::kDoStopMoving)(mover);
            return 0;
        }

        void* NpcMover(TESObjectREFR* ref)
        {
            void* m = ref && IsActor(ref) ? static_cast<void*>(static_cast<Actor*>(ref)->actorMover) : nullptr;
            return m && At<uintptr_t>(m, 0) == mover::kActorMoverTable ? m : nullptr;
        }
    }

    void GuardWalks()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C};
        if (HookStart(mover::kEndOfPathCheck, kStart, sizeof(kStart), reinterpret_cast<const void*>(&EndCheck), g_endCheck))
            LOG_INFO("Walks: an NPC whose path has nothing to walk it with stops instead of crashing the game");
        else
            LOG_WARN("Walks: the game's code at %08X isn't as expected; left alone, so an NPC that has lost its walk can "
                "still crash the game", static_cast<uint32_t>(mover::kEndOfPathCheck));
    }

    std::string WalkText(TESObjectREFR* ref)
    {
        void* m = NpcMover(ref);
        return m ? Text(m) : "no NPC mover";
    }

#ifdef NVCOOP_LAB
    void LabWalkGuard(bool on) { g_off = !on; }

    std::string LabWalks()
    {
        return "walkguard=" + std::to_string(g_endCheck && !g_off) + " ended=" + std::to_string(g_ended.load());
    }

    bool LabEmptyWalk(TESObjectREFR* ref)
    {
        void* m = NpcMover(ref);
        void* handler = m ? At<void*>(m, mover::kPathHandler) : nullptr;
        if (AiThreadsRunning() || !handler || !At<void*>(m, mover::kPath) || !At<void*>(handler, mover::kHandlerPath) ||
            At<int16_t>(m, mover::kNodeAhead) == 0)
            return false;
        reinterpret_cast<void(__thiscall*)(void*)>((*static_cast<uintptr_t**>(handler))[mover::kClearMovementSlot])(handler);
        return !At<void*>(handler, mover::kHandlerPath);
    }
#endif
}
