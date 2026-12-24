// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/add_loop_guard.h"

#include "game/addresses.h"
#include "game/havok.h"
#include "game/internal.h"
#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

// A physics body is put in the world together with what is linked to it: constraints, and actions such as the one that
// turns a sentry turret upright. Each of those first looks whether its body is in a world, and if not, adds it. While
// the world is locked (being stepped, or changed by another thread) Havok only notes the body down for later, so it is
// still in no world when its action looks: the action adds the body, which adds the action, until the thread's stack is
// full (seen 2026-12-23, by a turret the friend had just come near). Here a body whose adding is under way on this
// thread isn't added again. It is noted down before its action is, so Havok later adds the two in the right order.
// After such an add the game also warns and adds the body by force; a body just noted down would then be in the list
// twice, so that is left out too.
namespace game
{
    namespace
    {
        // bhkRigidBody::Add and ForceAdd, and their places in the function tables of bhkRigidBody and bhkRigidBodyT
        constexpr uintptr_t kAdd = 0x00C8DB50, kForceAdd = 0x00C8DCB0;
        constexpr uintptr_t kAddPlaces[] = {0x01030250, 0x010C8838}, kForcePlaces[] = {0x0103027C, 0x010C8864};
        constexpr uint32_t kReferences = 0x06;     // hkReferencedObject's count; the list for later holds one
        constexpr uint32_t kHkWorldLocks = 0x94;   // hkpWorld: above 0 it only notes changes down
        using AddFn = bool(__thiscall*)(char* body, char* world);

        struct Adding { const char* body; const Adding* outer; };
        thread_local const Adding* t_adding = nullptr;   // the bodies whose adding is under way on this thread
        thread_local const char* t_noted = nullptr;      // the body whose last add only noted it down
        std::atomic<uint32_t> g_again{0}, g_forced{0};
#ifdef NVCOOP_LAB
        constexpr int kDeep = 200;   // with the guard off: the loop is proven, and the stack still has room
        std::atomic<bool> g_off{false};
        thread_local bool t_stop = false;   // the loop is proven: nothing more is added until all adds under way have ended
        std::atomic<uint32_t> g_loops{0}, g_noted{0};
        bool Off() { return g_off; }
#else
        bool Off() { return false; }
#endif

        template <class T>
        T& At(void* of, uint32_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(of) + offset); }

        char* HavokOf(char* object) { return object ? At<char*>(object, layout::kHavokObject) : nullptr; }
        bool InWorld(char* hk) { return hk && At<void*>(hk, layout::kHkWorldObjectWorld); }

        // times this body's adding is under way on this thread
        int Under(const char* body)
        {
            int n = 0;
            for (const Adding* a = t_adding; a; a = a->outer)
                n += a->body == body;
            return n;
        }

        // whether the add of this body stops here
        bool Again(const char* body)
        {
#ifdef NVCOOP_LAB
            if (!t_adding)
                t_stop = false;
            if (t_stop)   // bodies that add each other branch at every round, so a limit on the depth alone never ends it
                return true;
#endif
            const int under = Under(body);
            if (under == 0)
                return false;
            if (!Off())
            {
                if (++g_again == 1)
                    LOG_INFO("Physics: a linked body came while its world was locked; it is added once, after that");
                return true;
            }
#ifdef NVCOOP_LAB
            if (under >= kDeep)
                return ++g_loops, t_stop = true;
#endif
            return false;
        }

        bool AddOnce(char* body, char* world, uintptr_t function)
        {
            struct Under
            {
                Adding adding;
                explicit Under(const char* body) : adding{body, t_adding} { t_adding = &adding; }
                ~Under() { t_adding = adding.outer; }
            } under(body);
            return reinterpret_cast<AddFn>(function)(body, world);
        }

        bool __fastcall Add(char* body, void*, char* world)
        {
            if (Again(body))
                return true;
            char* hk = HavokOf(body);
            const uint16_t before = hk ? At<uint16_t>(hk, kReferences) : 0;
            const bool added = AddOnce(body, world, kAdd);
            char* hkWorld = HavokOf(world);
            const bool noted = hk && !InWorld(hk) && hkWorld && At<volatile int>(hkWorld, kHkWorldLocks) != 0 &&
                At<uint16_t>(hk, kReferences) > before;
            t_noted = noted ? body : nullptr;
#ifdef NVCOOP_LAB
            g_noted += noted;
#endif
            return added;
        }

        bool __fastcall ForceAdd(char* body, void*, char* world)
        {
            const bool noted = std::exchange(t_noted, nullptr) == body && !InWorld(HavokOf(body));
            if (Again(body))
                return true;
            if (noted && !Off())
                return ++g_forced, true;
            return AddOnce(body, world, kForceAdd);
        }

        bool Put(uintptr_t place, const void* function)
        {
            auto* slot = reinterpret_cast<const void**>(place);
            DWORD old;
            if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
                return false;
            *slot = function;
            VirtualProtect(slot, sizeof(*slot), old, &old);
            return true;
        }
    }

    void GuardBodyAdds()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        for (int i = 0; i < 2; ++i)
            if (*reinterpret_cast<const uintptr_t*>(kAddPlaces[i]) != kAdd ||
                *reinterpret_cast<const uintptr_t*>(kForcePlaces[i]) != kForceAdd)
            {
                LOG_WARN("Physics: the game's code that adds a body isn't as expected, so a turret can still crash it");
                return;
            }
        bool put = true;
        for (int i = 0; i < 2; ++i)   // the forced add first: alone it changes nothing
            put = Put(kForcePlaces[i], reinterpret_cast<const void*>(&ForceAdd)) && put;
        for (int i = 0; i < 2; ++i)
            put = Put(kAddPlaces[i], reinterpret_cast<const void*>(&Add)) && put;
        if (put)
            LOG_INFO("Physics: a linked body isn't added twice while its world is locked");
        else
            LOG_WARN("Physics: the game's code that adds a body couldn't be changed, so a turret can still crash it");
    }

#ifdef NVCOOP_LAB
    void LabAddGuard(bool on) { g_off = !on; }

    std::string LabAdds()
    {
        const bool in = *reinterpret_cast<const uintptr_t*>(kAddPlaces[0]) == reinterpret_cast<uintptr_t>(&Add);
        return "addguard=" + std::to_string(in && !g_off) + " noted=" + std::to_string(g_noted.load()) + " again=" +
            std::to_string(g_again.load()) + " forced=" + std::to_string(g_forced.load()) + " loops=" +
            std::to_string(g_loops.load());
    }

    namespace
    {
        constexpr uint32_t kLinks = 0x14;   // bhkRigidBody: its constraints and actions, a list of {object, next}
        struct Link { void* object; const Link* next; };

        void LinkedUnder(char* object, int depth, std::vector<char*>& out)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 32)
                return;
            auto* body = static_cast<char*>(RigidBodyOf(node));
            if (body && At<Link>(body, kLinks).object)
                out.push_back(body);
            char* const* children = At<char* const*>(node, layout::kNiNodeChildren);
            const uint16_t slots = At<uint16_t>(node, layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (children[i])
                    LinkedUnder(children[i], depth + 1, out);
        }

        // as the game does it at the end of its own changes (hkpWorld::addEntity)
        void Unlock(char* hkWorld)
        {
            if (--At<int>(hkWorld, kHkWorldLocks) != 0 || At<uint8_t>(hkWorld, 0x9C))
                return;
            if (At<int>(hkWorld, 0x8C))
                reinterpret_cast<void(__thiscall*)(void*)>(0x00C91120)(hkWorld);
            if (At<int>(hkWorld, 0xA4) == 1 && At<int>(hkWorld, 0x90))
                reinterpret_cast<void(__thiscall*)(void*)>(0x00C91140)(hkWorld);
        }
    }

    std::string LabAddLocked(TESObjectREFR* ref)
    {
        constexpr uint32_t kGameWorld = 0x350;   // hkpWorld: the bhkWorld it belongs to
        constexpr uint32_t kCollects = 0x18;     // bhkWorld: above 0 it collects bodies, and the loop can't start
        if (AiThreadsRunning())
            return "busy";
        std::vector<char*> bodies;
        LinkedUnder(ref ? reinterpret_cast<char*>(ref->GetNiNode()) : nullptr, 0, bodies);
        int tried = 0, back = 0;
        for (char* body : bodies)
        {
            char* hk = HavokOf(body);
            char* hkWorld = InWorld(hk) ? At<char*>(hk, layout::kHkWorldObjectWorld) : nullptr;
            char* world = hkWorld ? At<char*>(hkWorld, kGameWorld) : nullptr;
            if (!world || At<int>(world, kCollects) || At<int>(hkWorld, kHkWorldLocks))
                continue;
            void** table = *reinterpret_cast<void***>(body);
            reinterpret_cast<bool(__thiscall*)(void*)>(table[0xA0 / 4])(body);   // Remove
            if (InWorld(hk))
                continue;
            ++tried;
            ++At<int>(hkWorld, kHkWorldLocks);
            reinterpret_cast<AddFn>(table[0x9C / 4])(body, world);
            Unlock(hkWorld);
            back += InWorld(hk);
        }
        return "linked=" + std::to_string(bodies.size()) + " tried=" + std::to_string(tried) + " back=" +
            std::to_string(back) + " " + LabAdds();
    }
#endif
}
