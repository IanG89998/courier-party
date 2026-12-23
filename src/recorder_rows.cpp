// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "nvse/PluginAPI.h"

#include "recorder_rows.h"

#include "coop/clock.h"
#include "coop/recorder.h"
#include "crash.h"
#include "game/far_cells.h"
#include "game/far_interior.h"
#include "game/screen.h"
#include "log.h"

#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

#include "plugin.h"

namespace
{
    constexpr uint32_t kAgainMs = 60000;   // a row that hasn't changed is told again: a mark keeps only 3 minutes

    // Rows are written when they change, and again now and then, so each mark can be read on its own.
    class Told
    {
    public:
        bool Same(uint64_t key, const rec::Fields& f, uint32_t now)
        {
            Last& last = m_last[key];
            if (last.at && last.what == f && now - last.at < kAgainMs)
                return true;
            last = {f, now | 1};
            return false;
        }
        void Row(const char* kind, uint64_t key, const rec::Fields& f, uint32_t now)
        {
            if (!Same(key, f, now))
                rec::Row(kind, f);
        }
        void Trim(uint32_t now)
        {
            std::erase_if(m_last, [&](const auto& l) { return now - l.second.at > 3 * kAgainMs; });
        }

    private:
        struct Last { rec::Fields what; uint32_t at = 0; };
        std::unordered_map<uint64_t, Last> m_last;
    };
    Told g_told;

    double Rounded(double v, double to) { return std::round(v / to) * to; }

    void Place(rec::Fields& f, const coop::Pose& p, double to)
    {
        f.Num("x", static_cast<int64_t>(Rounded(p.x, to))).Num("y", static_cast<int64_t>(Rounded(p.y, to)))
            .Num("z", static_cast<int64_t>(Rounded(p.z, to))).Id("space", p.space);
    }

    // The host's reference for one of ours (0: only this game has it).
    uint32_t Shared(uint32_t ref)
    {
        return g_coop.GetRole() == coop::Role::Friend ? g_npcs.HostRefOf(ref) : ref;
    }

    std::string Who(uint32_t ref)
    {
        TESObjectREFR* r = ref ? game::LookupRef(ref) : nullptr;
        if (!r)
            return "";
        if (r == game::Player())
            return g_coop.GetRole() == coop::Role::Friend ? "player " + std::to_string(g_coop.MyPlayerId()) : "host";
        if (int id = g_standIns.PlayerIdOf(r); id >= 0)
            return id == 0 ? "host" : "player " + std::to_string(id);
        char text[16];
        uint32_t shared = Shared(ref);
        std::snprintf(text, sizeof(text), "%08X", shared ? shared : ref);
        return text;
    }

    void Players(uint32_t now)
    {
        coop::Pose me{};
        game::GetPose(game::Player(), me);
        rec::Fields f;
        Place(f, me, 1);
        char menus[128] = "";
        if (game::InMenuMode())
            game::OpenMenus(menus, sizeof(menus));
        f.Num("hp", static_cast<int64_t>(game::Health(game::Player()))).Yes("down", g_downed).Text("menus", menus);
        g_told.Row("me", 1, f, now);
        if (!g_coop.InGame())
            return;
        for (const auto& [id, remote] : g_coop.Remotes())
        {
            rec::Fields p;
            p.Num("player", id);
            if (coop::Pose at; remote.motion.Sample(now, at))
                Place(p, at, 1);
            TESObjectREFR* who = g_standIns.Character(id);
            p.Num("hp", static_cast<int64_t>(remote.health)).Id("standin", who ? game::RefId(who) : 0);
            if (coop::Pose s; who && game::GetPose(who, s))
                p.Num("sx", static_cast<int64_t>(s.x)).Num("sy", static_cast<int64_t>(s.y)).Num("sz", static_cast<int64_t>(s.z));
            g_told.Row("player", 0x100 + id, p, now);
        }
    }

    // Who hurt whom, by how much: every hit this game saw, not only the players'.
    void HitRows()
    {
        for (const game::Hit& hit : game::TakeSeenHits())
        {
            TESObjectREFR* by = hit.attackerRef ? game::LookupRef(hit.attackerRef) : nullptr;
            rec::Row("hit", rec::Fields().Text("ref", Who(hit.targetRef)).Text("by", Who(hit.attackerRef))
                .Id("with", by && game::IsActor(by) ? game::HeldWeaponId(by) : 0).Real("lost", hit.damage)
                .Yes("killed", hit.killed));
        }
    }

    void NpcRows(uint32_t now)
    {
        bool isFriend = g_coop.GetRole() == coop::Role::Friend && g_coop.InGame();
        static std::vector<TESObjectREFR*> s_actors;
        s_actors.clear();
        game::NearbyActors(s_actors);
        std::vector<uint32_t> mates = game::Teammates();
        std::set<uint32_t> companions(mates.begin(), mates.end());
        size_t rows = 0;
        for (TESObjectREFR* a : s_actors)
        {
            if (!a || a == game::Player() || g_standIns.IsStandIn(a) || ++rows > 120)
                continue;
            uint32_t local = game::RefId(a), host = Shared(local);
            coop::Pose at{};
            game::GetPose(a, at);
            const char* name = game::Name(a);
            bool dead = game::IsDead(a);
            rec::Fields f;
            f.Id("ref", host ? host : local);
            if (local != host)
                f.Id("here", local);
            f.Text("name", name ? name : "");
            Place(f, at, 32);
            f.Num("hp", static_cast<int64_t>(game::Health(a))).Num("max", static_cast<int64_t>(game::MaxHealth(a)))
                .Yes("dead", dead).Id("weapon", game::HeldWeaponId(a))
                .Text("state", !isFriend ? "own" : g_npcs.SwitchedOffForCopy(local) ? "off" : g_npcs.IsHeld(local) ? "held" :
                    host && g_npcs.CopiedFromHost(local) ? "copy" : "own");
            if (!dead)
                f.Text("fights", Who(game::CombatTarget(a)));
            if (companions.count(local))
            {
                std::string gear;
                char id[12];
                for (uint32_t item : game::Gear(a, false))
                {
                    std::snprintf(id, sizeof(id), "%s%08X", gear.empty() ? "" : " ", item);
                    gear += id;
                }
                f.Yes("companion", true).Yes("waits", game::IsWaiting(a)).Text("gear", gear);
            }
            g_told.Row("npc", 0x100000000ull | local, f, now);
        }
        if (!isFriend)
            return;
        for (const auto& [ref, why] : g_npcs.NotHere())
        {
            rec::Fields f;
            f.Id("ref", ref).Text("why", why);
            g_told.Row("missing", 0x200000000ull | ref, f, now);
        }
    }

    void DoorRows(uint32_t now)
    {
        static std::vector<TESObjectREFR*> s_doors;
        s_doors.clear();
        game::DoorsNear(s_doors, 6000);
        for (TESObjectREFR* d : s_doors)
        {
            game::DoorInfo door = game::ReadDoor(d);
            rec::Fields f;
            f.Id("ref", game::RefId(d)).Num("open", door.open).Yes("locked", door.locked).Num("level", door.lockLevel);
            g_told.Row("door", 0x300000000ull | game::RefId(d), f, now);
        }
    }

    void ItemRows(uint32_t now)
    {
        static std::vector<TESObjectREFR*> s_items;
        s_items.clear();
        game::ItemsNear(s_items, 3000);
        size_t rows = 0;
        for (TESObjectREFR* r : s_items)
        {
            game::WorldItem w = game::ReadWorldItem(r);
            uint32_t local = game::RefId(r);
            uint32_t host = g_coop.GetRole() == coop::Role::Friend ? g_coop.HostItemOf(local) : local;
            if (!game::IsThere(w) || ++rows > 150)
                continue;
            rec::Fields f;
            f.Id("ref", host ? host : local);
            if (host != local)
                f.Id("here", local);
            f.Id("base", w.base).Num("count", w.count < 1 ? 1 : w.count).Num("x", static_cast<int64_t>(Rounded(w.x, 32)))
                .Num("y", static_cast<int64_t>(Rounded(w.y, 32))).Num("z", static_cast<int64_t>(Rounded(w.z, 32)));
            g_told.Row("item", 0x400000000ull | local, f, now);
        }
    }

    void ScreenRow(uint32_t now)
    {
        game::ScreenLook look = game::ReadScreen();
        std::string effects;
        char one[12];
        for (size_t i = 0; i < look.effects.size() && i < 16; ++i)
        {
            std::snprintf(one, sizeof(one), "%s%08X", i ? " " : "", look.effects[i]);
            effects += one;
        }
        g_told.Row("screen", 2, rec::Fields().Id("weather", look.weather).Id("forced", look.forced).Text("effects", effects), now);
    }

    // Stages by the quests' fingerprints; variables of the quests that run, a few quests a time.
    void QuestRows(uint32_t now)
    {
        static std::map<uint32_t, uint32_t> s_prints;
        static std::map<uint32_t, std::map<uint32_t, double>> s_variables;
        static size_t s_next = 0;
        std::vector<std::pair<uint32_t, uint32_t>> prints;
        game::QuestFingerprints(prints);
        bool first = s_prints.empty();
        for (const auto& [id, print] : prints)
        {
            uint32_t& last = s_prints[id];
            if (last == print)
                continue;
            last = print;
            game::QuestInfo q;
            if (first || !game::ReadQuest(id, q))
                continue;
            rec::Fields f;
            f.Id("quest", id).Text("name", q.name).Num("stage", q.stage).Num("flags", q.flags);
            std::string objectives;
            for (const auto& [objective, status] : q.objectives)
                objectives += (objectives.empty() ? "" : " ") + std::to_string(objective) + "=" + std::to_string(status & 3);
            rec::Row("quest", f.Text("objectives", objectives));
        }
        for (size_t looked = 0; !prints.empty() && looked < 24; ++looked)
        {
            uint32_t id = prints[s_next++ % prints.size()].first;
            bool known = s_variables.count(id) != 0;
            auto& last = s_variables[id];
            int told = 0;
            for (const auto& [variable, value] : game::QuestVariables(id))
            {
                auto [at, isNew] = last.try_emplace(variable, value);
                if (isNew || at->second == value)
                    continue;
                double before = at->second;
                at->second = value;
                if (known && ++told <= 8)
                    rec::Row("variable", rec::Fields().Id("quest", id).Num("index", variable).Real("from", before).Real("to", value));
            }
        }
    }
}

void RecordMemory()
{
    AddressSpace a = GetAddressSpace();
    rec::Row("memory", rec::Fields().Num("free_mb", a.freeMb).Num("largest_mb", LargestFreeMb()).Num("dropped", rec::Dropped()));
}

const std::string& RecorderFolder()
{
    static const std::string s_folder = [] {
        // beside this game's log, and numbered like it when two games run from one folder
        char path[MAX_PATH];
        DWORD n = GetFullPathNameA(Log::FilePath(), MAX_PATH, path, nullptr);
        std::string log = n && n < MAX_PATH ? path : "NVCoop.log";
        size_t name = log.rfind("NVCoop"), dot = log.rfind('.');
        return name == std::string::npos || dot == std::string::npos || dot < name + 6 ? std::string("NVCoop-recent") :
            log.substr(0, name) + "NVCoop-recent" + log.substr(name + 6, dot - name - 6);
    }();
    return s_folder;
}

void RecordRows(uint32_t now)
{
    HitRows();
    // one kind of look a frame, each about once a second or slower: no frame gets them all
    static uint32_t s_due[7] = {};
    struct Look { void (*run)(uint32_t); uint32_t every; };
    static const Look kLooks[] = {{Players, 500}, {NpcRows, 1000}, {DoorRows, 1000}, {ItemRows, 2000}, {QuestRows, 1000}, {ScreenRow, 1000},
        {[](uint32_t t) { g_told.Trim(t); }, 60000}};
    for (size_t i = 0; i < std::size(kLooks); ++i)
        if (coop::IsDue(now, s_due[i]))
        {
            s_due[i] = now + kLooks[i].every;
            kLooks[i].run(now);
            return;
        }
}
