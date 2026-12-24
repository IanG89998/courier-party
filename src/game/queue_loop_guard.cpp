// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/queue_loop_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/havok.h"
#include "game/hook_code.h"
#include "game/internal.h"
#include "crash.h"
#include "log.h"

#include "nvse/GameObjects.h"
#include "nvse/GameForms.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

// While a physics world is locked, Havok only notes changes to it down in a list (hkpWorldOperationQueue), and whoever
// unlocks it works that list off (executeAllPending). That takes the whole list, carries out one change after the other,
// and after each one looks whether something new is on the list; if so it calls itself first. When another thread locks
// the world meanwhile, each change is only noted down again, so it calls itself for as long as the world stays locked.
// That is for good: working off the list holds Havok's lock for reference counts all the time, and a thread that has the
// world locked waits for that lock as soon as it counts a reference. So the stack fills up (the host's game, 2026-12-23).
// Merges of two groups of touching bodies are on a list of their own, which it goes round without end in the same way.
// Here, once the world is found locked, what is left goes back on the list in its order, and the function returns. The
// thread that has the world locked then goes on, and works the list off as it unlocks the world, as always; if it has
// just done so, the next one to unlock it does, at the latest the next step of the physics.
// At its end the game's function also empties the list, which was always empty there; now it may not be.
// All of this runs under that lock for reference counts, so plain variables do.
namespace game
{
    namespace
    {
        constexpr uintptr_t kExecute = 0x00CF7C10, kMergeCall = 0x00CF7CD6, kMerge = 0x00CB5570;
        constexpr uintptr_t kLoopNew = 0x00CF82C0, kEnd = 0x00CF82DB;   // "anything new on the list?", and after the last
        constexpr uint8_t kLoopNewBytes[] = {0x83, 0x7F, 0x04, 0x00, 0x74, 0x07, 0x8B, 0xCF, 0xE8, 0x43, 0xF9, 0xFF, 0xFF};
        constexpr uint8_t kEndBytes[] = {0x57, 0x8D, 0x4C, 0x24, 0x38, 0xE8, 0x2B, 0x69, 0x0A, 0x00, 0xC7, 0x47, 0x04, 0, 0, 0};
        constexpr uintptr_t kThreadMemory = 0x00C85750, kReserveMore = 0x00C90940, kAddReference = 0x00C90510;
        constexpr uint32_t kThreadAllocator = 0x10;
        constexpr uint32_t kWorldLocks = 0x94, kWorldPending = 0x8C, kWorldQueue = 0x88;
        constexpr uint8_t kMergeType = 0x0C;
        constexpr int kDeep = 50;   // of lists within lists, if the world is locked and unlocked by turns
        constexpr int kLoopProven = 200;

        struct Change { uint32_t words[5]; };
        static_assert(sizeof(Change) == 0x14);
        struct ChangeList { Change* data; int size; int room; };
        struct Queue { ChangeList changes; char* world; ChangeList merges; };
        static_assert(sizeof(Queue) == 0x1C);
        struct Kept { Queue* queue; Change merge; };

        std::vector<Kept> g_kept;   // merges for the end of the call under way
        int g_depth = 0;
        std::atomic<uint32_t> g_handed{0}, g_merges{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_loops{0};
        int g_mergeRounds = 0;
        bool Off() { return g_off; }
#else
        bool Off() { return false; }
#endif

        template <class T>
        T& At(void* of, uint32_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(of) + offset); }

        bool Locked(char* world) { return At<volatile int>(world, kWorldLocks) != 0; }

        void Append(ChangeList& list, const Change& change)
        {
            if (list.size == (list.room & 0x3FFFFFFF))
            {
                char* memory = reinterpret_cast<char*(__cdecl*)()>(kThreadMemory)();
                reinterpret_cast<void(__cdecl*)(void*, ChangeList*, int)>(kReserveMore)(
                    At<void*>(memory, kThreadAllocator), &list, sizeof(Change));
            }
            list.data[list.size++] = change;
        }

        void Say()
        {
            LOG_INFO("Physics: the world was locked again while its waiting changes were worked off; the rest waits for the "
                "next unlock");
#ifdef NVCOOP_LAB
            LogAllThreads("Physics");   // who has it locked
#endif
        }

        // After a change is carried out. True: the rest of this call's changes is back on the list, and the call ends.
        // The changes keep the references they hold, so nothing is counted here.
        bool __cdecl After(Queue* queue, const char* changeAt4, int left)
        {
            if (queue->changes.size == 0)
                return false;
            const bool locked = Locked(queue->world);
            bool stop = locked || g_depth >= kDeep;
#ifdef NVCOOP_LAB
            if (Off())
            {
                stop = g_depth >= kLoopProven;
                g_loops += stop;
            }
#endif
            if (!stop)
            {
                ++g_depth;
                reinterpret_cast<void(__thiscall*)(Queue*)>(kExecute)(queue);
                --g_depth;
                if (queue->changes.size == 0)
                    return false;
            }
            const auto* change = reinterpret_cast<const Change*>(changeAt4 - 4);
            for (int i = 1; i < left; ++i)
                Append(queue->changes, change[i]);
            At<int>(queue->world, kWorldPending) += left;
            if (++g_handed == 1)
                Say();
            return true;
        }

        // Instead of hkpWorldOperationUtil::mergeIslands, which puts it back on the list being worked off
        void __cdecl Merge(char* world, char* a, char* b)
        {
            bool keep = Locked(world);
#ifdef NVCOOP_LAB
            if (Off() && keep)
            {
                keep = ++g_mergeRounds >= kLoopProven;
                g_loops += keep;
            }
#endif
            if (!keep)
                return reinterpret_cast<void(__cdecl*)(char*, char*, char*)>(kMerge)(world, a, b);
            for (char* body : {a, b})   // the game's loop lets go of them after this
                reinterpret_cast<void(__thiscall*)(char*)>(kAddReference)(body);
            Kept k{At<Queue*>(world, kWorldQueue), {}};
            k.merge.words[0] = kMergeType;
            k.merge.words[1] = reinterpret_cast<uint32_t>(a);
            k.merge.words[2] = reinterpret_cast<uint32_t>(b);
            g_kept.push_back(k);
            if (++g_merges == 1)
                Say();
        }

        // Before the game empties the list. True: something is on it, so it stays
        bool __cdecl Keep(Queue* queue)
        {
            size_t others = 0;
            for (const Kept& k : g_kept)
                if (k.queue == queue)
                {
                    Append(queue->merges, k.merge);
                    ++At<int>(queue->world, kWorldPending);
                }
                else
                    g_kept[others++] = k;
            g_kept.resize(others);
#ifdef NVCOOP_LAB
            g_mergeRounds = 0;
#endif
            return queue->changes.size != 0;
        }

        // in executeAllPending: edi the queue, esi the change + 4, [esp+20] the changes left with this one
        __declspec(naked) void LoopNew()
        {
            __asm {
                mov eax, dword ptr [esp + 20h]
                push eax
                push esi
                push edi
                call After
                add esp, 0Ch
                test al, al
                jne ends
                mov eax, 0x00CF82CD
                jmp eax
            ends:
                mov eax, 0x00CF82DB
                jmp eax
            }
        }

        // [esp+34] the call's own list, whose memory the game gives back to the queue
        __declspec(naked) void End()
        {
            __asm {
                push edi
                call Keep
                add esp, 4
                test al, al
                jne stays
                push edi
                lea ecx, [esp + 38h]
                mov eax, 0x00D9EC10
                call eax
                mov dword ptr [edi + 4], 0
            stays:
                mov eax, 0x00CF82EC
                jmp eax
            }
        }
    }

    void GuardPhysicsQueue()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        const auto* call = reinterpret_cast<const uint8_t*>(kMergeCall);
        int32_t rel;
        std::memcpy(&rel, call + 1, 4);
        uintptr_t unused;
        const bool expected = call[0] == 0xE8 && kMergeCall + 5 + rel == kMerge &&
            std::memcmp(reinterpret_cast<const void*>(kLoopNew), kLoopNewBytes, sizeof(kLoopNewBytes)) == 0 &&
            std::memcmp(reinterpret_cast<const void*>(kEnd), kEndBytes, sizeof(kEndBytes)) == 0;
        // the end first: alone it changes nothing, and the other two need it
        if (expected && HookStartAt(kEnd, kEndBytes, sizeof(kEndBytes), reinterpret_cast<const void*>(&End), &unused) &&
            HookStartAt(kLoopNew, kLoopNewBytes, sizeof(kLoopNewBytes), reinterpret_cast<const void*>(&LoopNew), &unused) &&
            HookCall(kMergeCall, reinterpret_cast<const void*>(&Merge)))
            LOG_INFO("Physics: changes that wait aren't tried again and again while the world is locked");
        else
            LOG_WARN("Physics: the game's list of waiting changes isn't as expected, so working it off can still fill the stack");
    }

#ifdef NVCOOP_LAB
    void LabQueueGuard(bool on) { g_off = !on; }

    std::string LabQueue()
    {
        const bool in = *reinterpret_cast<const uint8_t*>(kLoopNew) == 0xE9;
        return "queueguard=" + std::to_string(in && !g_off) + " handed=" + std::to_string(g_handed.load()) + " merges=" +
            std::to_string(g_merges.load()) + " loops=" + std::to_string(g_loops.load());
    }

    namespace
    {
        constexpr uint32_t kBodyMotion = 0xE8, kBodyIsland = 0xCC, kBodyLinks = 0x14, kReferences = 0x06;
        constexpr uintptr_t kLockAll = 0x00C90490, kUnlockAll = 0x00C904E0, kRemoveReference = 0x00C905B0;
        constexpr uintptr_t kAddEntity = 0x00C914D0, kRemoveEntity = 0x00C91620, kWorkOff = 0x00C91120;
        struct Loose { char* hk; int references; };
        std::vector<Loose> g_loose;
        char* g_looseWorld = nullptr;

        void LooseUnder(char* object, int depth)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 32 || g_loose.size() >= 8)
                return;
            auto* body = static_cast<char*>(RigidBodyOf(node));
            char* hk = body ? At<char*>(body, layout::kHavokObject) : nullptr;
            char* world = hk ? At<char*>(hk, layout::kHkWorldObjectWorld) : nullptr;
            const int motion = hk ? At<uint8_t>(hk, kBodyMotion) : 0;
            if (world && motion >= 1 && motion <= 3 && !At<void*>(body, kBodyLinks) && (!g_looseWorld || world == g_looseWorld))
            {
                g_looseWorld = world;
                g_loose.push_back({hk, At<uint16_t>(hk, kReferences)});
            }
            char* const* children = At<char* const*>(node, layout::kNiNodeChildren);
            const uint16_t slots = At<uint16_t>(node, layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (children[i])
                    LooseUnder(children[i], depth + 1);
        }

        struct Other { char* world; char* body; HANDLE locked; };

        // as any thread of the game that changes the world: it has it locked, and counts a reference
        DWORD WINAPI LockAndCount(void* p)
        {
            auto* o = static_cast<Other*>(p);
            auto* locks = &At<volatile LONG>(o->world, kWorldLocks);
            InterlockedIncrement(locks);
            SetEvent(o->locked);
            reinterpret_cast<void(__thiscall*)(char*)>(kAddReference)(o->body);
            reinterpret_cast<void(__thiscall*)(char*)>(kRemoveReference)(o->body);
            InterlockedDecrement(locks);
            return 0;
        }
    }

    std::string LabQueueLocked(const TESObjectCELL* cell)
    {
        if (AiThreadsRunning())
            return "busy";
        g_loose.clear();
        g_looseWorld = nullptr;
        for (auto* n = cell ? &cell->objectList.m_listHead : nullptr; n; n = n->next)
            if (TESObjectREFR* ref = n->data; ref && !IsActor(ref) && !(ref->flags & (layout::kRefDeleted | layout::kRefDisabled)))
                LooseUnder(reinterpret_cast<char*>(ref->GetNiNode()), 0);
        char* world = g_looseWorld;
        if (g_loose.size() < 4)
            return "bodies=" + std::to_string(g_loose.size()) + " tried=0 " + LabQueue();
        if (At<int>(world, kWorldLocks) || At<int>(world, kWorldPending))
            return "busy";
        // two are merged into one group, the others leave the world and come back
        int merges = 0;
        ++At<int>(world, kWorldLocks);
        if (At<void*>(g_loose[0].hk, kBodyIsland) != At<void*>(g_loose[1].hk, kBodyIsland))
            reinterpret_cast<void(__cdecl*)(char*, char*, char*)>(kMerge)(world, g_loose[0].hk, g_loose[1].hk), ++merges;
        for (size_t i = 2; i < g_loose.size(); ++i)
        {
            bool gone;
            reinterpret_cast<void(__thiscall*)(char*, bool*, char*)>(kRemoveEntity)(world, &gone, g_loose[i].hk);
            reinterpret_cast<void*(__thiscall*)(char*, char*, int)>(kAddEntity)(world, g_loose[i].hk, 0);
        }
        --At<int>(world, kWorldLocks);
        Other other{world, g_loose[2].hk, CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        reinterpret_cast<void(__cdecl*)()>(kLockAll)();
        HANDLE thread = CreateThread(nullptr, 0, &LockAndCount, &other, 0, nullptr);
        const bool locked = thread && WaitForSingleObject(other.locked, 1000) == WAIT_OBJECT_0;
        Sleep(2);
        const bool stillLocked = Locked(world);   // it waits for us, as we hold the lock for reference counts
        reinterpret_cast<void(__thiscall*)(char*)>(kWorkOff)(world);
        const Queue* queue = At<Queue*>(world, kWorldQueue);
        const int waiting = queue->changes.size, waitingMerges = queue->merges.size;
        reinterpret_cast<void(__cdecl*)()>(kUnlockAll)();
        if (thread)
        {
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
        }
        CloseHandle(other.locked);
        return "bodies=" + std::to_string(g_loose.size()) + " tried=" + std::to_string(locked && stillLocked) + " merge=" +
            std::to_string(merges) + " waiting=" + std::to_string(waiting) + " waitingmerges=" + std::to_string(waitingMerges) +
            " " + LabQueue();
    }

    std::string LabQueueCheck()
    {
        if (!g_looseWorld)
            return "nothing";
        const Queue* queue = At<Queue*>(g_looseWorld, kWorldQueue);
        int back = 0;
        std::string references;
        for (const Loose& l : g_loose)
        {
            back += At<char*>(l.hk, layout::kHkWorldObjectWorld) == g_looseWorld;
            references += (references.empty() ? "" : ",") + std::to_string(At<uint16_t>(l.hk, kReferences) - l.references);
        }
        return "bodies=" + std::to_string(g_loose.size()) + " back=" + std::to_string(back) + " waiting=" +
            std::to_string(queue->changes.size) + " waitingmerges=" + std::to_string(queue->merges.size) + " locks=" +
            std::to_string(At<int>(g_looseWorld, kWorldLocks)) + " references=" + references;
    }
#endif
}
