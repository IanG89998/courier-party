// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/weapon_guard.h"

#include "game/addresses.h"
#include "game/claims.h"
#include "game/internal.h"
#include "log.h"

#include <cstdint>
#include <cstdlib>
#include <vector>

// An NPC's weapon is changed on three threads: the main thread works through the equipment queue, an AI thread lets the
// NPC choose, and the thread that builds an NPC's model puts the weapon in its hand. Each change
// (MiddleHighProcess::SetCurrentWeapon) makes a list of the files the weapon needs, keeps it in the NPC's process, and
// then fills it. A second change of the same NPC in that moment lets go of the first one's list, which is freed while
// it is being filled (a crash at FalloutNV.exe+83D6CF). Here the second waits for the first, for the same NPC only.
namespace game
{
    namespace
    {
        using SetFn = bool(__thiscall*)(void* process, void* weapon, void* node, bool force);
        SetFn g_set = nullptr;   // the game's own
        Claims g_claims(500);
#ifdef NVCOOP_LAB
        std::atomic<bool> g_off{false};
        std::atomic<uint32_t> g_changed{0}, g_together{0};
        struct Busy { std::atomic<void*> process{nullptr}; std::atomic<DWORD> thread{0}; };
        Busy g_busy[16];

        class Watch   // counts the changes of one NPC that overlap, guard or not
        {
        public:
            explicit Watch(void* process)
            {
                const DWORD me = GetCurrentThreadId();
                for (Busy& b : g_busy)
                    if (b.process == process && b.thread != me)
                    {
                        ++g_together;
                        break;
                    }
                for (Busy& b : g_busy)
                {
                    void* none = nullptr;
                    if (b.process.compare_exchange_strong(none, process))
                    {
                        b.thread = me;
                        m_busy = &b;
                        break;
                    }
                }
            }
            ~Watch()
            {
                if (m_busy)
                    m_busy->process = nullptr;
            }
        private:
            Busy* m_busy = nullptr;
        };
#endif

        bool __fastcall Set(void* process, void*, void* weapon, void* node, bool force)
        {
#ifdef NVCOOP_LAB
            ++g_changed;
            Watch watch(process);
            Claims::Hold hold(g_claims, g_off ? nullptr : process);
#else
            Claims::Hold hold(g_claims, process);
#endif
            return g_set(process, weapon, node, force);
        }
    }

    void GuardWeaponChanges()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        HookStart(addr::kSetCurrentWeapon, kStart, sizeof(kStart), reinterpret_cast<const void*>(&Set), g_set);
        if (g_set)
            LOG_INFO("Weapons: an NPC's weapon is changed by one thread at a time");
        else
            LOG_WARN("Weapons: the game's code that changes a weapon isn't as expected, so two changes at once can still "
                "crash");
    }

#ifdef NVCOOP_LAB
    namespace
    {
        using QueueFn = void(__thiscall*)(void* weapon, int priority, void* list, bool player);
        QueueFn g_queue = nullptr;
        std::atomic<int> g_slow{0};
        std::vector<uint32_t> g_refs;   // the main thread's
        uint32_t g_given = 0;

        void __fastcall Queue(void* weapon, void*, int priority, void* list, bool player)
        {
            if (int ms = g_slow)
                Sleep(ms);
            g_queue(weapon, priority, list, player);
        }
    }

    void LabWeaponGuard(bool on) { g_off = !on; }

    void LabWeaponSlow(int ms, const char* refs)
    {
        static const uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};
        if (!g_queue)
            HookStart(addr::kQueueWeaponFiles, kStart, sizeof(kStart), reinterpret_cast<const void*>(&Queue), g_queue);
        g_refs.clear();
        for (char* next = nullptr; refs && *refs; refs = *next ? next + 1 : next)
        {
            uint32_t ref = std::strtoul(refs, &next, 16);
            if (next == refs)
                break;
            g_refs.push_back(ref);
        }
        g_slow = ms;
    }

    void LabWeaponFrame()
    {
        if (!g_slow)
            return;
        const DWORD me = GetCurrentThreadId();
        for (Busy& b : g_busy)
        {
            void* process = b.process;
            if (!process || b.thread == me)
                continue;
            for (uint32_t id : g_refs)
            {
                TESObjectREFR* ref = LookupRef(id);
                if (!ref || !IsActor(ref) || static_cast<Actor*>(ref)->baseProcess != process)
                    continue;
                TESForm* weapon = LookupForm(HeldWeaponId(ref));
                if (!weapon)
                    break;
                ++g_given;
                using EquipFn = void(__thiscall*)(void* actor, void* item, int count, void* extra, bool now, bool force, bool sound);
                reinterpret_cast<EquipFn>(addr::kActorEquipObject)(ref, weapon, 1, nullptr, true, true, false);
                break;
            }
        }
    }

    std::string LabWeapons()
    {
        return "weaponguard=" + std::to_string(g_set && !g_off) + " slow=" + std::to_string(g_slow.load()) + " changed=" +
            std::to_string(g_changed.load()) + " given=" + std::to_string(g_given) + " together=" +
            std::to_string(g_together.load()) + " waited=" + std::to_string(g_claims.waited.load()) + " gaveup=" +
            std::to_string(g_claims.gaveUp.load());
    }
#endif
}
