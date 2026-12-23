// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/progress.h"

#include "coop/clock.h"
#include "game/disguise.h"
#include "game/game.h"
#include "log.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 250;
        constexpr uint32_t kReputationLookMs = 1000;
        constexpr uint32_t kReputationResendMs = 10000;
        constexpr uint32_t kQuietAfterJoinMs = 10000;
        constexpr uint32_t kTravelLookMs = 2000;
        constexpr uint32_t kPartyResendMs = 2000;
        // a difference from the host's totals that lasts this long is ours alone: a kill only our game saw, or XP
        // the host didn't take (a friend's hit kills in the host's game up to 1 s later, main.cpp)
        constexpr uint32_t kSettleMs = 2000;
        // the most XP the host adds for one thing a friend's game saw and it didn't (a challenge); kill, lock, hack
        // and discovery XP never come this way: the host's game pays those itself
        constexpr int32_t kMaxFriendXp = 1000;
        // a friend tells the host about a place it found up to 2 s later (kTravelLookMs), and may have moved on
        constexpr float kFoundReachSlack = 1500;

        int GameSettingNumber(const char* name)
        {
            std::string value = Evaluate((std::string("GetNumericGameSetting ") + name).c_str());
            char* end = nullptr;
            long n = std::strtol(value.c_str(), &end, 10);
            return end && end != value.c_str() ? static_cast<int>(n) : 0;
        }
    }

    int Progress::DiscoveryXp()
    {
        if (m_discoveryXp < 0)
            m_discoveryXp = (std::max)(0, GameSettingNumber("iXPRewardDiscoverMapMarker"));
        return m_discoveryXp;
    }

    float Progress::FoundReach()
    {
        if (m_foundReach < 0)
            m_foundReach = static_cast<float>((std::max)(0, GameSettingNumber("iMapMarkerRevealDistance"))) +
                kFoundReachSlack;
        return m_foundReach;
    }

    void Progress::Update(coop::Coop& coop, uint32_t now)
    {
        if (!coop.InGame())
        {
            if (m_wasInGame)
            {
                m_watcher.Forget();
                m_sentReputations.clear();
                m_hostReputations.clear();
                m_reputationDiffers.clear();
                m_travelWatcher.Forget();
                m_joins = 0;
                m_travelJoins = 0;
                m_partyJoins = 0;
                m_hasParty = m_hasSent = false;
                m_kills = -1;
                m_differsSince = 0;
                m_foundHere.clear();
                m_foundKnown = false;
            }
            m_wasInGame = false;
            return;
        }
        if (!m_wasInGame)
            m_quietUntil = now + kQuietAfterJoinMs;
        m_wasInGame = true;
        bool host = coop.GetRole() == coop::Role::Host;

        if (host)
            HostProgress(coop, now);
        else
            FriendProgress(coop, now);
        Reputations(coop, now, host);
        Travel(coop, now, host);

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && (m_sharedXp || m_gotXp || m_reputationsSet || m_corrections))
                LOG_INFO("Progress: %s %d XP; %u corrections to the host's XP, karma and kills; %u reputations set to "
                    "the host's", host ? "added from friends'" : "told the host about", host ? m_gotXp : m_sharedXp,
                    m_corrections, m_reputationsSet);
            m_nextLog = now + 60000;
            m_sharedXp = m_gotXp = 0;
            m_reputationsSet = m_corrections = 0;
        }
    }

    // The host's game decides XP, karma and kill counts. Its own kills and dialogue pay in its game, and so do a
    // friend's kills of NPCs both games have: the host's NPC dies as its player's kill (main.cpp). A friend can only
    // tell it about XP its game can't see (picking a lock, hacking, finding a place); karma and kills never come
    // from a friend. Friends get the totals and show them.
    void Progress::HostProgress(coop::Coop& coop, uint32_t now)
    {
        for (const net::Progress& p : coop.TakeProgress())
        {
            int32_t xp = (std::min)(p.xp, kMaxFriendXp);
            if (xp > 0)
            {
                GiveXp(xp);
                m_gotXp += xp;
            }
            LOG_DEBUG("Progress: %s's game gained %d XP%s; we add %d%s", coop.NameOf(p.playerId).c_str(), p.xp,
                p.karma ? " and karma" : "", xp, p.karma ? " XP, not the karma (ours decides)" : "");
        }
        if (!coop::IsDue(now, m_nextLook))
            return;
        m_nextLook = now + kLookMs;
        net::PartyProgress party = Mine();
        coop.SetMyXp(party.xp);
        bool resend = coop::IsDue(now, m_nextPartyResend) || coop.Joins() != m_partyJoins;
        if (m_hasSent && party == m_sent && !resend)
            return;
        coop.SendPartyProgress(party);
        if (!(m_hasSent && party == m_sent))
            LOG_DEBUG("Progress: ours now %d XP, %d karma, %d people and %d creatures killed; told the friends",
                party.xp, party.karma, party.peopleKilled, party.creaturesKilled);
        m_sent = party;
        m_hasSent = true;
        m_partyJoins = coop.Joins();
        m_nextPartyResend = now + kPartyResendMs;
    }

    void Progress::FriendProgress(coop::Coop& coop, uint32_t now)
    {
        coop.TakeProgress();   // only the host's totals count here
        net::PartyProgress heard;
        if (coop.TakePartyProgress(heard))
        {
            m_party = heard;
            m_hasParty = true;
        }
        if (!coop::IsDue(now, m_nextLook))
            return;
        m_nextLook = now + kLookMs;
        net::PartyProgress mine = Mine();
        int32_t kills = mine.peopleKilled + mine.creaturesKilled;
        bool killed = m_kills >= 0 && kills > m_kills;
        m_kills = kills;
        // XP our game gave by itself. From a kill, the host pays it if the kill was in its game too; otherwise the
        // host is told, and decides
        coop::Gain own = m_watcher.Look(mine.xp, mine.karma);
        int found = FoundHere();   // the host pays places found, once it hears of them (Travel)
        if (own.xp > 0 && !killed)
            own.xp -= found * DiscoveryXp();
        if (own.xp > 0 && !killed)
        {
            coop.ShareProgress(own.xp, 0);
            m_sharedXp += own.xp;
            LOG_DEBUG("Progress: our game gave %d XP; told the host", own.xp);
        }
        if (!m_hasParty)
            return;
        if (mine == m_party)
        {
            m_differsSince = 0;
            return;
        }
        // what the host is told, and the host's kill of a friend's NPC, take a moment to come back in its totals
        if (!m_differsSince)
            m_differsSince = now;
        if (now - m_differsSince < kSettleMs)
            return;
        m_differsSince = 0;
        ++m_corrections;
        bool quiet = !coop::IsDue(now, m_quietUntil);
        if (m_party.xp > mine.xp)
        {
            m_watcher.Expect(m_party.xp - mine.xp, 0);
            GiveXp(m_party.xp - mine.xp);
            if (quiet)
                Notify(("Co-op: caught up to the host's level (+" + std::to_string(m_party.xp - mine.xp) +
                    " XP)").c_str(), 6);
        }
        else if (m_party.xp < mine.xp)
            SetXp(m_party.xp);
        if (m_party.karma != mine.karma)
        {
            m_watcher.Expect(0, m_party.karma - mine.karma);
            GiveKarma(m_party.karma - mine.karma);
        }
        if (mine.peopleKilled >= 0 && m_party.peopleKilled >= 0 && m_party.peopleKilled != mine.peopleKilled)
            ChangeKillCount(KillStat::People, m_party.peopleKilled - mine.peopleKilled);
        if (mine.creaturesKilled >= 0 && m_party.creaturesKilled >= 0 &&
            m_party.creaturesKilled != mine.creaturesKilled)
            ChangeKillCount(KillStat::Creatures, m_party.creaturesKilled - mine.creaturesKilled);
        m_kills = m_party.peopleKilled + m_party.creaturesKilled;
        LOG_INFO("Progress: ours set to the host's: XP %d -> %d, karma %d -> %d, people killed %d -> %d, creatures "
            "killed %d -> %d", mine.xp, m_party.xp, mine.karma, m_party.karma, mine.peopleKilled, m_party.peopleKilled,
            mine.creaturesKilled, m_party.creaturesKilled);
    }

    net::PartyProgress Progress::Mine()
    {
        return {PlayerXp(), PlayerKarma(), KillCount(KillStat::People), KillCount(KillStat::Creatures)};
    }

    void Progress::Travel(coop::Coop& coop, uint32_t now, bool host)
    {
        if (m_mapMarkers.empty())
        {
            m_mapMarkers = MapMarkers();
            LOG_INFO("Progress: %zu map markers", m_mapMarkers.size());
        }
        std::vector<uint32_t> heard = coop.TakeTravelMarkers();
        std::vector<uint32_t> relay;
        std::string lastName;
        uint32_t unlocked = 0;
        bool quiet = !coop::IsDue(now, m_quietUntil);
        for (uint32_t id : heard)
        {
            TESObjectREFR* marker = LookupRef(id);
            if (!marker || std::find(m_mapMarkers.begin(), m_mapMarkers.end(), marker) == m_mapMarkers.end())
                continue;
            if (m_travelWatcher.Look(id))
                relay.push_back(id);
            if (CanTravelTo(marker))
                continue;
            m_foundHere.insert(id);   // unlocked here for someone else's find: our game paid nothing
            UnlockTravel(marker);
            ++unlocked;
            lastName = MarkerName(marker);
            // the host's game pays a place a friend found, as it would have paid our player: only one the friend is
            // at (not the places of its own save, told at a join), and only once, since it is ours now too
            int32_t xp = host && !quiet && FriendAt(coop, marker) ? DiscoveryXp() : 0;
            GiveXp(xp);
            LOG_INFO("Progress: fast travel to %08X %s unlocked (someone else found it)%s", id, lastName.c_str(),
                xp ? (", " + std::to_string(xp) + " XP paid here").c_str() : "");
        }
        if (host && !relay.empty())
            coop.ShareTravelMarkers(relay);
        if (unlocked == 1 && !lastName.empty())
            Notify(("Fast travel unlocked: " + lastName).c_str());
        else if (unlocked > 1)
            Notify(("Co-op: " + std::to_string(unlocked) + " places unlocked for fast travel").c_str());

        if (!coop::IsDue(now, m_nextTravelLook))
            return;
        m_nextTravelLook = now + kTravelLookMs;
        if (host && coop.Joins() != m_travelJoins)
        {
            m_travelJoins = coop.Joins();
            m_travelWatcher.Forget();
        }
        std::vector<uint32_t> mine;
        for (TESObjectREFR* marker : m_mapMarkers)
            if (CanTravelTo(marker) && m_travelWatcher.Look(RefId(marker)))
                mine.push_back(RefId(marker));
        if (mine.empty())
            return;
        coop.ShareTravelMarkers(mine);
        LOG_INFO("Progress: told the %s about %zu places we can fast travel to (%zu known)", host ? "friends" :
            "host", mine.size(), m_travelWatcher.Known());
    }

    // places our game found since we last looked: not known at the join, nor told us by others. Our game paid XP for
    // each, which is the host's to pay
    int Progress::FoundHere()
    {
        if (m_mapMarkers.empty())
            m_mapMarkers = MapMarkers();
        int found = 0;
        for (TESObjectREFR* marker : m_mapMarkers)
            if (CanTravelTo(marker) && m_foundHere.insert(RefId(marker)).second && m_foundKnown)
                ++found;
        m_foundKnown = true;
        return found;
    }

    bool Progress::FriendAt(coop::Coop& coop, TESObjectREFR* marker)
    {
        coop::Pose it;
        if (!GetPose(marker, it))
            return false;
        for (const auto& [peer, player] : coop.Players())
        {
            coop::Pose them;
            if (player.joined && coop.PlayerPose(player.id, them) && coop::Within(them, it, FoundReach()))
                return true;
        }
        return false;
    }

    void Progress::Reputations(coop::Coop& coop, uint32_t now, bool host)
    {
        if (host)
        {
            if (!coop::IsDue(now, m_nextReputationLook))
                return;
            m_nextReputationLook = now + kReputationLookMs;
            bool all = coop::IsDue(now, m_nextReputationResend) || coop.Joins() != m_joins;
            if (all)
                m_nextReputationResend = now + kReputationResendMs;
            m_joins = coop.Joins();
            // reputation is the host's game's: a friend's dialogue, terminals and activators run here too, and its
            // kills of NPCs both games have are our player's kills here
            for (const auto& [playerId, g] : coop.TakeReputationGains())
                LOG_INFO("Progress: %s's game changed reputation %08X (fame %+.0f, infamy %+.0f); not taken (ours "
                    "decides)", coop.NameOf(playerId).c_str(), g.form, g.fame, g.infamy);
            std::vector<net::Reputation> send;
            for (const ReputationInfo& r : ReadTrueReputations())
            {
                auto sent = m_sentReputations.find(r.form);
                bool changed = sent == m_sentReputations.end() || sent->second != std::make_pair(r.fame, r.infamy);
                if (changed || all)
                {
                    send.push_back({r.form, r.fame < 0 ? 0 : r.fame, r.infamy < 0 ? 0 : r.infamy});
                    m_sentReputations[r.form] = {r.fame, r.infamy};
                }
            }
            if (!send.empty())
                coop.SendReputations(send);
            return;
        }
        std::vector<net::Reputation> heard = coop.TakeReputations();
        bool look = coop::IsDue(now, m_nextReputationLook);
        if (heard.empty() && !look)
            return;
        if (look)
            m_nextReputationLook = now + kReputationLookMs;
        bool quiet = !coop::IsDue(now, m_quietUntil);
        std::vector<ReputationInfo> mine = ReadReputations();
        for (const net::Reputation& h : heard)
            m_hostReputations[h.form] = {h.fame, h.infamy};
        for (const ReputationInfo& r : mine)
        {
            auto it = m_hostReputations.find(r.form);
            if (it == m_hostReputations.end())
                continue;
            // our own faction armour clears it for as long as we wear it; the host's comes back when it's off
            if (ReputationHidden(r.form))
            {
                m_reputationDiffers.erase(r.form);
                continue;
            }
            auto [fame, infamy] = it->second;
            if (r.fame == fame && r.infamy == infamy)
            {
                m_reputationDiffers.erase(r.form);
                continue;
            }
            bool fromHost = std::any_of(heard.begin(), heard.end(), [&](const net::Reputation& h) {
                return h.form == r.form; });
            // a change our game made by itself (our kill, our dialogue line) goes back to the host's once the
            // host's own change has had time to come
            if (!fromHost)
            {
                auto since = m_reputationDiffers.try_emplace(r.form, now).first;
                if (now - since->second < kSettleMs)
                    continue;
            }
            m_reputationDiffers.erase(r.form);
            WriteReputation(r.form, fame, infamy);
            ++m_reputationsSet;
            LOG_DEBUG("Progress: reputation %08X %s set to the host's (fame %.0f -> %.0f, infamy %.0f -> %.0f)%s",
                r.form, r.name.c_str(), r.fame, fame, r.infamy, infamy, fromHost ? "" : "; ours had changed alone");
            if (fromHost && !quiet && !r.name.empty())
            {
                if (fame > r.fame)
                    Notify(("Fame gained with " + r.name).c_str());
                if (infamy > r.infamy)
                    Notify(("Infamy gained with " + r.name).c_str());
            }
        }
    }
}
