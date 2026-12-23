// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/copy_guard.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/havok.h"
#include "game/internal.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>
#include <cstring>

#include <windows.h>

// The first object that uses a model gets the model itself, and later ones get copies of it. So the game's thread that
// copies models (BackgroundCloneThread) can read a physics body that the main thread is working on. Both lock the
// body's physics world, but a body that isn't in a world has nothing to lock. When the main thread then changes how
// the body moves (hkpRigidBody::setMotionType builds its motion anew in place), the copying thread can meet a
// half-built one: "R6025 pure virtual function call", an error box on that thread. Its queue then never empties, and the
// next loading screen waits for it for ever. Here the two wait for each other, for a body without a world only; with
// one, the game's own lock does it. The reading side takes no other lock while it holds this one.
namespace game
{
    namespace
    {
        using SetMotionFn = void(__cdecl*)(char* body, int type, int activation, int filter);
        using ReadFn = void(__thiscall*)(void* body, void* info);
        SetMotionFn g_setMotion = nullptr;   // the game's own
        ReadFn g_copyInfo = nullptr, g_getInfo = nullptr;
        CRITICAL_SECTION g_bodyLock;
        std::atomic<uint32_t> g_changed{0}, g_read{0}, g_waited{0};
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
#endif

        class Hold
        {
        public:
            explicit Hold(bool wanted) : m_held(wanted)
            {
#ifdef NVCOOP_LAB
                m_held = m_held && !g_off;
#endif
                if (!m_held || TryEnterCriticalSection(&g_bodyLock))
                    return;
                ++g_waited;
                EnterCriticalSection(&g_bodyLock);
            }
            ~Hold() { if (m_held) LeaveCriticalSection(&g_bodyLock); }
            Hold(const Hold&) = delete;
            Hold& operator=(const Hold&) = delete;
        private:
            bool m_held;
        };

        void __cdecl SetMotion(char* body, int type, int activation, int filter)
        {
            Hold hold(!*reinterpret_cast<void**>(body + layout::kHkWorldObjectWorld));
            ++g_changed;
            g_setMotion(body, type, activation, filter);
        }

        void __fastcall CopyInfo(void* body, void*, void* info)   // bhkRigidBody::CopyCinfo
        {
            Hold hold(true);
            ++g_read;
            g_copyInfo(body, info);
        }

        void __fastcall GetInfo(void* body, void*, void* info)   // hkpRigidBody::getCinfo
        {
            Hold hold(true);
            ++g_read;
            g_getInfo(body, info);
        }

        bool Calls(uintptr_t site, uintptr_t to)
        {
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const uint8_t*>(site) + 1, 4);
            return *reinterpret_cast<const uint8_t*>(site) == 0xE8 && site + 5 + rel == to;
        }
    }

    void GuardBodyCopies()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        if (!Calls(addr::kSetMotionCall, addr::kSetMotion) || !Calls(addr::kCopyInfoCall, addr::kCopyInfo) ||
            !Calls(addr::kGetInfoCall, addr::kGetInfo))
            return LOG_WARN("Models: the game's code that copies physics bodies isn't as expected; left alone, so a "
                "loading screen can still hang");
        InitializeCriticalSection(&g_bodyLock);
        g_setMotion = reinterpret_cast<SetMotionFn>(addr::kSetMotion);
        g_copyInfo = reinterpret_cast<ReadFn>(addr::kCopyInfo);
        g_getInfo = reinterpret_cast<ReadFn>(addr::kGetInfo);
        bool all = HookCall(addr::kSetMotionCall, reinterpret_cast<const void*>(&SetMotion)) != 0;
        all = HookCall(addr::kCopyInfoCall, reinterpret_cast<const void*>(&CopyInfo)) && all;
        all = HookCall(addr::kGetInfoCall, reinterpret_cast<const void*>(&GetInfo)) && all;
        if (all)
            LOG_INFO("Models: a physics body isn't copied while the game changes how it moves");
        else
            LOG_WARN("Models: the game's code that copies physics bodies couldn't all be changed; a loading screen can "
                "still hang");
    }

#ifdef NVCOOP_LAB
    namespace
    {
        void* BodyUnder(char* object, int depth)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 32)
                return nullptr;
            if (void* body = RigidBodyOf(node))
                return body;
            char* const* children = *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren);
            uint16_t slots = *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (void* body = children[i] ? BodyUnder(children[i], depth + 1) : nullptr)
                    return body;
            return nullptr;
        }

        struct Race
        {
            alignas(16) char wrapper[0x40];   // a bhkRigidBody that holds the copied Havok body
            alignas(16) char info[0x400];
            std::atomic<bool> stop{false};
            std::atomic<uint32_t> reads{0};
        };

        DWORD WINAPI ReadOn(void* param)
        {
            Race& race = *static_cast<Race*>(param);
            for (; !race.stop; ++race.reads)
                CopyInfo(race.wrapper, nullptr, race.info);
            return 0;
        }
    }

    void LabCopyGuard(bool on) { g_off = !on; }

    std::string LabCopyRace(int seconds)
    {
        auto* player = Player();
        if (!g_setMotion || !player || !player->parentCell)
            return "not hooked, or no cell";
        void* body = nullptr;
        TESObjectREFR* of = nullptr;
        for (auto* node = &player->parentCell->objectList.m_listHead; node && !body; node = node->next)
            if (node->data && node->data != player && node->data->GetNiNode())
                body = BodyUnder(reinterpret_cast<char*>((of = node->data)->GetNiNode()), 0);
        char* havok = body ? *reinterpret_cast<char**>(static_cast<char*>(body) + layout::kHavokObject) : nullptr;
        if (!havok)
            return "no body in this cell";
        // a copy of its own, in no world: the game's objects stay as they are. Both are kept, for a thread that hangs
        char* copy = reinterpret_cast<char*(__thiscall*)(char*)>(addr::kHkBodyClone)(havok);
        auto* race = new Race;
        std::memcpy(race->wrapper, body, sizeof race->wrapper);
        std::memcpy(race->wrapper + layout::kHavokObject, &copy, sizeof copy);
        HANDLE thread = CreateThread(nullptr, 256 * 1024, ReadOn, race, 0, nullptr);
        if (!thread)
            return "no thread";
        uint32_t changes = 0;
        for (uint64_t end = GetTickCount64() + seconds * 1000ull; GetTickCount64() < end; ++changes)
            reinterpret_cast<void(__thiscall*)(char*, int, int, int)>(addr::kHkSetMotionType)(
                copy, changes & 1 ? 5 : 4, 1, 0);   // held in place and moved by hand, in turn
        race->stop = true;
        bool ended = WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0;
        CloseHandle(thread);
        char of8[16];
        std::snprintf(of8, sizeof of8, "%08X", of->refID);
        return std::string(ended ? "both threads went on" : "the copying thread hangs") + "; body of " + of8 + ", " +
            std::to_string(changes) + " changes, " + std::to_string(race->reads.load()) + " copies; " + LabCopies();
    }

    std::string LabCopies()
    {
        return "copyguard=" + std::to_string(g_setMotion && !g_off) + " changed=" + std::to_string(g_changed.load()) +
            " read=" + std::to_string(g_read.load()) + " waited=" + std::to_string(g_waited.load());
    }
#endif
}
