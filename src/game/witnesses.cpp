// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/witnesses.h"

#include "coop/call_scan.h"
#include "coop/friend_murders.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/hook_code.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <mutex>

namespace game
{
    namespace
    {
        struct Crime   // the start of the game's
        {
            uint32_t seen, kind;
            TESObjectREFR* victim;
            TESObjectREFR* criminal;
        };
        static_assert(offsetof(Crime, criminal) == 0x0C);

        std::mutex g_lock;   // the game may let its AI threads finish a death
        coop::FriendMurders g_murders;
        thread_local TESObjectREFR* t_doneBy = nullptr;   // both only within the alarm of a friend's kill
        thread_local Crime* t_crime = nullptr;

        using NoticeFn = int(__thiscall*)(TESObjectREFR*, bool, TESObjectREFR*, bool*, bool, bool, int, bool*);
        NoticeFn g_notice = nullptr;
        int __fastcall NoticeHook(TESObjectREFR* watcher, void*, bool anew, TESObjectREFR* whom, bool* detected, bool a,
            bool b, int c, bool* visible)
        {
            return IsStandIn(watcher) ? 0 : g_notice(watcher, anew, whom, detected, a, b, c, visible);
        }

        using WitnessesFn = void*(__thiscall*)(void*, Crime*);
        WitnessesFn g_witnesses = nullptr;
        void* __fastcall MurderHook(void* lists, void*, Crime* crime)
        {
            if (t_doneBy && !t_crime && crime && crime->criminal == Player())
            {
                crime->criminal = t_doneBy;
                t_crime = crime;
            }
            return g_witnesses(lists, crime);
        }

        using AlarmFn = void(__thiscall*)(TESObjectREFR*, TESObjectREFR*);
        AlarmFn g_alarm = nullptr;
        void __fastcall AlarmHook(TESObjectREFR* victim, void*, TESObjectREFR* killer)
        {
            if (victim && killer == Player())
            {
                std::lock_guard<std::mutex> hold(g_lock);
                TESObjectREFR* by = LookupRef(g_murders.Take(victim->refID, GetTickCount()));
                t_doneBy = by && IsStandIn(by) ? by : nullptr;
            }
            if (t_doneBy)
                LOG_DEBUG("Witnesses: %08X was killed by another player's character %08X; asking who saw that one",
                    victim->refID, t_doneBy->refID);
            g_alarm(victim, killer);
            if (t_crime)   // the game keeps its list of crimes, in saves too
                t_crime->criminal = Player();
            t_doneBy = nullptr;
            t_crime = nullptr;
        }
    }

    bool InstallWitnesses()
    {
        static bool s_done = false;
        if (s_done)
            return true;
        auto find = [](uintptr_t in, size_t size, uintptr_t target)
        {
            return coop::FindOnlyCall(reinterpret_cast<const uint8_t*>(in), size, in, target);
        };
        const long notice = find(addr::kCrimeWitnesses, addr::kCrimeWitnessesSize, addr::kActorDetectionScore);
        const long murder = find(addr::kMurderAlarm, addr::kMurderAlarmSize, addr::kCrimeWitnesses);
        const long death = find(addr::kDoDeathStuff, addr::kDoDeathStuffSize, addr::kMurderAlarm);
        s_done = notice >= 0 && murder >= 0 && death >= 0 &&
            HookCall(addr::kCrimeWitnesses + notice, reinterpret_cast<const void*>(&NoticeHook), g_notice) &&
            HookCall(addr::kMurderAlarm + murder, reinterpret_cast<const void*>(&MurderHook), g_witnesses) &&
            HookCall(addr::kDoDeathStuff + death, reinterpret_cast<const void*>(&AlarmHook), g_alarm);
        return s_done;
    }

    void NoteMurderer(const TESObjectREFR* victim, const TESObjectREFR* friendsCharacter)
    {
        if (!victim)
            return;
        std::lock_guard<std::mutex> hold(g_lock);
        if (friendsCharacter)
            g_murders.Note(victim->refID, friendsCharacter->refID, GetTickCount());
        else
            g_murders.Forget(victim->refID);
    }
}
