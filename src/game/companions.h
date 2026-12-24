// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"

#include <cstdint>
#include <map>
#include <set>
#include <vector>

class TESForm;

namespace game
{
    class StandIns;

    // the host's game has run this dialogue line, said to an NPC by <player>: Freeside's bodyguards (coop/bodyguards.h)
    void BodyguardLineRan(uint32_t line, uint8_t player);
    bool GuardIsHired(uint32_t ref);   // by any player
    // the host's: a friend hired Orris, and now everyone is there, or it is off and he can be hired again
    void OrrisWalks(coop::Coop& coop, bool walks);

    class Companions
    {
    public:
        void Update(coop::Coop& coop, const StandIns& standIns, uint32_t now);
        void FriendLineRan(uint8_t playerId, uint32_t now);
        void ReleaseAll();
        void Loaded();   // a save: a guard who isn't hired in it is nobody's

    private:
        void Follow(uint32_t ref, uint8_t playerId, coop::Coop& coop, const StandIns& standIns);
        void Release(uint32_t ref, const char* why);
        TESForm* PackageFor(uint8_t playerId, TESObjectREFR* leader);
        void UpdateGuards(coop::Coop& coop, const StandIns& standIns, bool look);
        void SetHired(uint32_t ref, bool hired);
        void EndGuard(uint32_t ref, bool sentOff, const char* why);
        std::map<uint32_t, uint8_t> m_assigned;
        std::map<uint32_t, uint8_t> m_guards;   // bodyguards for hire, by the friend who hired them
        struct Package { TESForm* form = nullptr; uint32_t target = 0; };
        std::map<uint8_t, Package> m_packages;
        std::vector<net::ScriptVar> m_guardVars;   // set by us, for the friends
        std::set<uint32_t> m_known;
        uint8_t m_lineFrom = 0;
        uint32_t m_lineAt = 0, m_nextLook = 0;
    };
}
