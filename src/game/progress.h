// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"
#include "coop/progress.h"

#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

class TESObjectREFR;

namespace game
{
    class Progress
    {
    public:
        void Update(coop::Coop& coop, uint32_t now);
        void Forget() { m_watcher.Forget(); m_travelWatcher.Forget(); m_kills = -1; m_differsSince = 0; }
        void Expect(int32_t xp, int32_t karma) { m_watcher.Expect(xp, karma); }

    private:
        void HostProgress(coop::Coop& coop, uint32_t now);
        void FriendProgress(coop::Coop& coop, uint32_t now);
        static net::PartyProgress Mine();
        void Reputations(coop::Coop& coop, uint32_t now, bool host);
        void Travel(coop::Coop& coop, uint32_t now, bool host);
        int FoundHere();
        bool FriendAt(coop::Coop& coop, TESObjectREFR* marker);
        int DiscoveryXp();
        float FoundReach();
        std::set<uint32_t> m_foundHere;
        bool m_foundKnown = false;
        int m_discoveryXp = -1;
        float m_foundReach = -1;
        coop::ProgressWatcher m_watcher;
        coop::TravelWatcher m_travelWatcher;
        std::vector<TESObjectREFR*> m_mapMarkers;
        uint32_t m_nextTravelLook = 0, m_travelJoins = 0;
        uint32_t m_nextLook = 0, m_nextReputationLook = 0, m_nextReputationResend = 0;
        std::map<uint32_t, std::pair<float, float>> m_sentReputations, m_hostReputations;
        std::map<uint32_t, uint32_t> m_reputationDiffers;
        uint32_t m_joins = 0;
        net::PartyProgress m_sent, m_party;
        bool m_hasSent = false, m_hasParty = false;
        uint32_t m_partyJoins = 0, m_nextPartyResend = 0, m_differsSince = 0;
        int32_t m_kills = -1;
        uint32_t m_quietUntil = 0;
        bool m_wasInGame = false;
        int32_t m_sharedXp = 0, m_gotXp = 0;
        uint32_t m_reputationsSet = 0, m_corrections = 0, m_nextLog = 0;
    };
}
