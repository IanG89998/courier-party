// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace coop
{
    // Places where a guard takes the weapons of whoever comes in. Their scripts know one player and keep one set of
    // "searched" variables. The host's game holds the variables of one player at a time: of whoever last used the
    // place's door or spoke to its guard. What the scripts then take or give back is that player's alone.
    // The Fort isn't here: a quest script of its own gives everything back by where the host's player stands.
    constexpr uint8_t kSearchHost = 0;   // the host among the players, as coop::kHostPlayerId
    struct SearchVar
    {
        uint32_t form, var;
    };
    struct SearchPlace
    {
        const char* where;
        uint32_t locker, guard;
        uint32_t scripts[3];   // of the doors in and out and of the box the guard walks into
        SearchVar vars[4];     // the first: they were searched
        bool stopsAnyone = false;   // the guard goes for an unsearched player who isn't even inside
    };
    constexpr SearchPlace kSearchPlaces[] = {
        {"the Silver Rush", 0x1715B3, 0x1185D4, {0x1715AE, 0x1715B1}, {{0x1185D4, 4}}},
        {"the Tops", 0x127D84, 0x128594, {0x129016, 0x1287E4}, {{0x128588, 1}, {0x128588, 4}, {0x128588, 5}}, true},
        {"the Ultra-Luxe", 0x16569C, 0x163466, {0x1777DE, 0x16568A}, {{0x10D2C6, 53}, {0x10D2C6, 70}}},
        {"Gomorrah", 0x12795C, 0x127956, {0x127959, 0x127958},
            {{0x10C721, 10}, {0x10C721, 14}, {0x10C721, 25}, {0x10C721, 26}}},
    };
    constexpr int kSearchPlaceCount = sizeof(kSearchPlaces) / sizeof(kSearchPlaces[0]);

    // The Ultra-Luxe's door out lets its user through a moment later, from a timer's script.
    constexpr uint32_t kTimedDoorScript = 0x16568A, kTimerScript = 0x168A80;

    // All of these are FalloutNV.esm's, always first in the load order.
    inline int SearchPlaceOfLocker(uint32_t ref)
    {
        for (int i = 0; ref && i < kSearchPlaceCount; ++i)
            if (kSearchPlaces[i].locker == ref)
                return i;
        return -1;
    }
    inline int SearchPlaceOfGuard(uint32_t ref)
    {
        for (int i = 0; ref && i < kSearchPlaceCount; ++i)
            if (kSearchPlaces[i].guard == ref)
                return i;
        return -1;
    }
    inline int SearchPlaceOfScript(uint32_t script)
    {
        for (int i = 0; script && i < kSearchPlaceCount; ++i)
            for (uint32_t s : kSearchPlaces[i].scripts)
                if (s == script)
                    return i;
        return -1;
    }
    inline bool IsSearchVar(uint32_t form, uint32_t var)
    {
        for (const SearchPlace& p : kSearchPlaces)
            for (const SearchVar& v : p.vars)
                if (v.form && v.form == form && v.var == var)
                    return true;
        return false;
    }

    class Searches
    {
    public:
        static constexpr uint32_t kHeldMs = 60000, kAfterGearMs = 1000, kLeavesMs = 3000, kWaitsMs = 120000;

        uint8_t Whose(int place) const { return m_places[place].player; }

        // <player> is at the place's door or guard now. read(var) and write(var, bits) reach the host's game.
        template <class ReadFn, class WriteFn>
        void Turn(int place, uint8_t player, uint32_t now, ReadFn read, WriteFn write, bool door = false)
        {
            Place& p = m_places[place];
            if (door)
            {
                m_kept[{place, player}].waits = true;
                m_kept[{place, player}].waitsUntil = now + kWaitsMs;
            }
            Hold(place, player, read, write);
            // the guard has nothing more to do with someone searched already, who is only talking
            p.until = now + (door || !read(kSearchPlaces[place].vars[0]) ? kHeldMs : kAfterGearMs);
            p.active = true;
            p.leaves = false;
        }
        // Whom the guard is to stop now; false: nobody in particular.
        template <class ReadFn> bool Stops(int place, uint8_t& player, ReadFn read) const
        {
            const Place& p = m_places[place];
            if (!p.active || p.leaves || read(kSearchPlaces[place].vars[0]))
                return false;
            player = p.player;
            return true;
        }
        // Their weapons were taken or given back: that script is still running, the host's values come back soon after.
        // Given back: it's over as soon as the scripts clear that they were searched, or the guard stops them again.
        template <class ReadFn> void GearMoved(int place, bool taken, uint32_t now, ReadFn read)
        {
            Place& p = m_places[place];
            p.leaves = !taken && read(kSearchPlaces[place].vars[0]);
            p.until = now + (p.leaves ? kLeavesMs : kAfterGearMs);
            m_kept[{place, m_places[place].player}].waits = false;
        }

        template <class ReadFn, class WriteFn>
        void Update(uint32_t now, ReadFn read, WriteFn write)
        {
            for (int i = 0; i < kSearchPlaceCount; ++i)
                if (m_places[i].active && (static_cast<int32_t>(now - m_places[i].until) >= 0 ||
                    (m_places[i].leaves && !read(kSearchPlaces[i].vars[0]))))
                    Rest(i, now, read, write);
        }
        template <class ReadFn, class WriteFn>
        void AllToHost(uint32_t now, ReadFn read, WriteFn write)
        {
            (void)now;
            for (int i = 0; i < kSearchPlaceCount; ++i)
                Hold(i, 0, read, write);
        }
        // Friends in the game now: one who left is searched nowhere.
        template <class ReadFn, class WriteFn>
        void Present(const std::vector<uint8_t>& friends, uint32_t now, ReadFn read, WriteFn write)
        {
            std::vector<uint8_t> gone;
            for (const auto& [key, values] : m_kept)
                if (key.second && std::find(friends.begin(), friends.end(), key.second) == friends.end())
                    gone.push_back(key.second);
            for (uint8_t player : gone)
            {
                Joined(player, now, read, write);
                for (int i = 0; i < kSearchPlaceCount; ++i)
                    m_kept.erase({i, player});
            }
        }

        // A save made now has the friend's values in the host's variables: the host's own go with it, and are put back
        // when it is loaded.
        struct Saved
        {
            uint32_t guard = 0;
            uint64_t bits[4] = {};
        };
        std::vector<Saved> ToSave() const
        {
            std::vector<Saved> out;
            for (int i = 0; i < kSearchPlaceCount; ++i)
            {
                auto host = m_kept.find({i, uint8_t(0)});
                if (!m_places[i].player || host == m_kept.end())
                    continue;
                Saved s;
                s.guard = kSearchPlaces[i].guard;
                for (int v = 0; v < 4; ++v)
                    s.bits[v] = host->second.bits[v];
                out.push_back(s);
            }
            return out;
        }
        template <class WriteFn>
        static bool Restore(const Saved& s, WriteFn write)
        {
            int place = SearchPlaceOfGuard(s.guard);
            for (int v = 0; place >= 0 && v < 4; ++v)
                if (kSearchPlaces[place].vars[v].form)
                    write(kSearchPlaces[place].vars[v], s.bits[v]);
            return place >= 0;
        }

        // What changed for a friend since the last call: their game's conversations check their own values.
        template <class ReadFn>
        std::vector<std::pair<uint8_t, net::ScriptVar>> Changes(ReadFn read)
        {
            std::vector<std::pair<uint8_t, net::ScriptVar>> out;
            for (int i = 0; i < kSearchPlaceCount; ++i)
                if (m_places[i].player)
                    Keep(i, read);
            for (auto& [key, values] : m_kept)
                for (int i = 0; key.second && i < 4; ++i)
                {
                    const SearchVar& v = kSearchPlaces[key.first].vars[i];
                    if (!v.form || (values.sent && values.sentBits[i] == values.bits[i]))
                        continue;
                    values.sentBits[i] = values.bits[i];
                    out.push_back({key.second, {v.form, v.var, values.bits[i]}});
                }
            for (auto& [key, values] : m_kept)
                values.sent = true;
            return out;
        }

        // A friend came in, or loaded a save: nobody has searched them, and their lockers give back what they hold.
        template <class ReadFn, class WriteFn>
        void Joined(uint8_t player, uint32_t now, ReadFn read, WriteFn write)
        {
            for (int i = 0; i < kSearchPlaceCount; ++i)
            {
                if (m_places[i].player == player)
                {
                    Hold(i, 0, read, write);
                    m_places[i].active = false;
                }
                m_kept[{i, player}] = {};
            }
        }
        // The host loads a save, whose values are the host's own.
        void Loaded()
        {
            for (Place& p : m_places)
                p = {};
        }
        void Clear() { *this = Searches(); }

    private:
        struct Values
        {
            uint64_t bits[4] = {}, sentBits[4] = {};
            bool sent = false;
            bool waits = false;   // came through the door; the guard hasn't seen to them yet
            uint32_t waitsUntil = 0;
        };
        struct Place
        {
            uint8_t player = 0;   // 0: the host
            uint32_t until = 0;
            bool active = false;
            bool leaves = false;
        };
        template <class ReadFn, class WriteFn>
        void Rest(int place, uint32_t now, ReadFn read, WriteFn write)
        {
            Keep(place, read);
            m_places[place].active = m_places[place].leaves = false;
            m_kept[{place, m_places[place].player}].waits = false;
            uint8_t searched = 0;
            for (auto& [key, values] : m_kept)
            {
                if (key.first != place)
                    continue;
                if (values.waits && !values.bits[0] && static_cast<int32_t>(now - values.waitsUntil) < 0)
                    return Turn(place, key.second, now, read, write);
                if (key.second && !searched && values.bits[0])
                    searched = key.second;
            }
            // While only a friend is inside, a guard who stops anyone would go for them again
            bool hosts = m_kept[{place, uint8_t(0)}].bits[0] || !kSearchPlaces[place].stopsAnyone;
            Hold(place, hosts ? uint8_t(0) : searched, read, write);
        }
        template <class ReadFn, class WriteFn> void Hold(int place, uint8_t player, ReadFn read, WriteFn write)
        {
            Place& p = m_places[place];
            if (p.player == player)
                return;
            Keep(place, read);
            p.player = player;
            const Values& theirs = m_kept[{place, player}];
            for (int i = 0; i < 4; ++i)
                if (kSearchPlaces[place].vars[i].form)
                    write(kSearchPlaces[place].vars[i], theirs.bits[i]);
        }
        template <class ReadFn> void Keep(int place, ReadFn read)
        {
            Values& v = m_kept[{place, m_places[place].player}];
            for (int i = 0; i < 4; ++i)
                if (kSearchPlaces[place].vars[i].form)
                    v.bits[i] = read(kSearchPlaces[place].vars[i]);
        }

        Place m_places[kSearchPlaceCount];
        std::map<std::pair<int, uint8_t>, Values> m_kept;
    };

    // One of those, as text to keep with the save
    inline std::string ToText(const Searches::Saved& s)
    {
        char out[128];
        std::snprintf(out, sizeof(out), "search %X %" PRIX64 " %" PRIX64 " %" PRIX64 " %" PRIX64,
            static_cast<unsigned>(s.guard), s.bits[0], s.bits[1], s.bits[2], s.bits[3]);
        return out;
    }
    inline bool FromText(const std::string& text, Searches::Saved& out)
    {
        unsigned guard = 0;
        uint64_t* b = out.bits;
        if (std::sscanf(text.c_str(), "search %X %" SCNx64 " %" SCNx64 " %" SCNx64 " %" SCNx64, &guard, &b[0], &b[1],
                &b[2], &b[3]) != 5)
            return false;
        out.guard = guard;
        return SearchPlaceOfGuard(guard) >= 0;
    }

    // In a friend's game: another player's use of a place runs here too, and its scripts change what is this
    // player's own. Their values are held until that use is over; what the host sends meanwhile replaces them.
    class OwnSearch
    {
    public:
        static constexpr uint32_t kHoldMs = 3000;

        template <class ReadFn> void OthersUse(int place, uint32_t now, ReadFn read)
        {
            if (place < 0)
                return;
            Hold& h = m_holds[place];
            if (!h.on)
                for (int i = 0; i < 4; ++i)
                    if (kSearchPlaces[place].vars[i].form)
                        h.bits[i] = read(kSearchPlaces[place].vars[i]);
            h.on = true;
            h.until = now + kHoldMs;
        }
        void OwnUse(int place)
        {
            if (place >= 0)
                m_holds[place].on = false;
        }
        void Told(uint32_t form, uint32_t var, uint64_t bits)
        {
            for (int p = 0; p < kSearchPlaceCount; ++p)
                for (int i = 0; i < 4; ++i)
                    if (kSearchPlaces[p].vars[i].form == form && kSearchPlaces[p].vars[i].var == var)
                        m_holds[p].bits[i] = bits;
        }
        template <class ReadFn, class WriteFn> void Update(uint32_t now, ReadFn read, WriteFn write)
        {
            for (int p = 0; p < kSearchPlaceCount; ++p)
            {
                Hold& h = m_holds[p];
                for (int i = 0; h.on && i < 4; ++i)
                    if (const SearchVar& v = kSearchPlaces[p].vars[i]; v.form && read(v) != h.bits[i])
                        write(v, h.bits[i]);
                if (h.on && static_cast<int32_t>(now - h.until) >= 0)
                    h.on = false;
            }
        }
        void Clear() { *this = OwnSearch(); }

    private:
        struct Hold
        {
            bool on = false;
            uint32_t until = 0;
            uint64_t bits[4] = {};
        };
        Hold m_holds[kSearchPlaceCount];
    };
}
