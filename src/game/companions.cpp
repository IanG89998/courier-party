// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/companions.h"

#include "coop/bodyguards.h"
#include "coop/clock.h"
#include "game/addresses.h"
#include "game/game.h"
#include "game/internal.h"
#include "game/pickpocket.h"
#include "game/script_vars.h"
#include "game/standins.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 1000;
        constexpr uint32_t kHireMs = 5000;
        constexpr float kGuardReach = 3000;

        struct GuardLineRan { coop::GuardLine line; uint8_t player; };
        std::vector<GuardLineRan> g_guardLines;

        double ScriptVarOf(uint32_t form, uint32_t var)
        {
            std::vector<net::ScriptVar> vars;
            ReadScriptVars(LookupForm(form), vars);
            double value = 0;
            for (const net::ScriptVar& v : vars)
                if (v.var == var)
                    std::memcpy(&value, &v.bits, sizeof(value));
            return value;
        }

        void SetScriptVar(uint32_t form, uint32_t var, double value)
        {
            uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            if (!WriteScriptVar(LookupForm(form), var, bits))
                LOG_WARN("Companions: %08X has no script variable %u", form, var);
        }

        void InPlayersFaction(TESObjectREFR* ref, bool in)   // rank 1 as the guards' own packages do
        {
            if (TESForm* faction = LookupForm(ids::kPlayerFaction); faction && g_pcFactionRank)
                g_scripts->CallFunctionAlt(g_pcFactionRank, ref, 2, faction, static_cast<uint32_t>(in ? 2 : 0));
        }

        // the nearest to the guard of those who fight whom it guards
        TESObjectREFR* AttackerOf(TESObjectREFR* guarded, TESObjectREFR* guard)
        {
            coop::Pose here, at;
            if (!GetPose(guard, here))
                return nullptr;
            std::vector<TESObjectREFR*> actors;
            NearbyActors(actors);
            TESObjectREFR* nearest = nullptr;
            float best = kGuardReach;
            for (TESObjectREFR* a : actors)
            {
                if (!a || a == guard || IsDead(a) || CombatTarget(a) != RefId(guarded) || IsStandIn(a) ||
                    IsTeammate(a) || !GetPose(a, at) || at.space != here.space)
                    continue;
                if (float d = std::hypot(at.x - here.x, at.y - here.y); d < best)
                {
                    best = d;
                    nearest = a;
                }
            }
            return nearest;
        }

        bool Indoors(uint32_t space)
        {
            const TESForm* form = LookupForm(space);
            return form && form->typeID == kFormType_TESObjectCELL;
        }
    }

    void BodyguardLineRan(uint32_t line, uint8_t player)
    {
        if (coop::GuardLine g = coop::GuardLineOf(line); g.ref)
            g_guardLines.push_back({g, player});
    }

    void Companions::FriendLineRan(uint8_t playerId, uint32_t now)
    {
        m_lineFrom = playerId;
        m_lineAt = now;
    }

    void Companions::Follow(uint32_t id, uint8_t playerId, coop::Coop& coop, const StandIns& standIns)
    {
        TESObjectREFR* ref = LookupRef(id);
        TESObjectREFR* leader = standIns.Character(playerId);
        if (!ref || !leader)
            return;
        TESForm* package = PackageFor(playerId, leader);
        if (!package)
            return LOG_WARN("Companions: couldn't make %s follow %s (no follow package)", Name(ref),
                coop.NameOf(playerId).c_str());
        if (const auto* t = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(package) +
            layout::kPackageTarget))
            LOG_DEBUG("Companions: follow package %08X aims at %08X (target type %u)", package->refID,
                RefId(*reinterpret_cast<TESObjectREFR* const*>(t + 4)), t[0]);
        SetWaiting(ref, false);
        GivePackage(ref, package);
        m_assigned[id] = playerId;
        LOG_INFO("Companions: %s (%08X) now follows %s", Name(ref), id, coop.NameOf(playerId).c_str());
    }

    TESForm* Companions::PackageFor(uint8_t playerId, TESObjectREFR* leader)
    {
        Package& p = m_packages[playerId];
        if (!p.form || p.target != RefId(leader))
        {
            p.form = FollowPackage(leader);
            p.target = RefId(leader);
        }
        return p.form;
    }

    // what a friend may say to the guard next depends on it
    void Companions::SetHired(uint32_t id, bool hired)
    {
        SetScriptVar(id, coop::kGuardHiredVar, hired ? 1 : 0);
        std::vector<net::ScriptVar> vars;
        ReadScriptVars(LookupForm(id), vars);
        for (const net::ScriptVar& v : vars)
            if (v.var == coop::kGuardHiredVar)
                m_guardVars.push_back(v);
    }

    void Companions::Loaded()
    {
        g_guardLines.clear();
        for (auto it = m_guards.begin(); it != m_guards.end();)
            it = ScriptVarOf(it->first, coop::kGuardHiredVar) == 1 ? std::next(it) : m_guards.erase(it);
    }

    bool GuardIsHired(uint32_t ref) { return ScriptVarOf(ref, coop::kGuardHiredVar) == 1; }

    void OrrisWalks(coop::Coop& coop, bool walks)
    {
        TESObjectREFR* orris = LookupRef(coop::kOrris);
        if (!orris || IsDead(orris))
            return;
        // his own package can have ended the job while the host was on the way
        SetScriptVar(coop::kOrris, coop::kGuardHiredVar, walks ? 1 : 0);
        std::vector<net::ScriptVar> vars;
        ReadScriptVars(orris, vars);
        std::erase_if(vars, [](const net::ScriptVar& v) { return v.var != coop::kGuardHiredVar; });
        coop.SendScriptVars(vars);
        if (!walks)
        {
            SetScriptVar(coop::kFreesideQuest, coop::kGuardsNowVar,
                (std::max)(0.0, ScriptVarOf(coop::kFreesideQuest, coop::kGuardsNowVar) - 1));
            for (const coop::OrrisThug& t : coop::kOrrisThugs)
            {
                char line[32];
                std::snprintf(line, sizeof(line), "moveto %08X", t.home);
                if (TESObjectREFR* thug = LookupRef(t.ref))
                    RunConsoleLine(line, thug);
            }
            QuestInfo q;
            const auto walk = ReadQuest(coop::kOrrisQuest, q) ? std::find_if(q.objectives.begin(), q.objectives.end(),
                [](const auto& o) { return o.first == coop::kOrrisWalkObjective; }) : q.objectives.end();
            if (walk != q.objectives.end() && (walk->second & 3) == 1)   // shown and not done
            {
                ShowObjective(coop::kOrrisQuest, coop::kOrrisWalkObjective, false);
                ShowObjective(coop::kOrrisQuest, coop::kOrrisAgainObjective, false);
                ShowObjective(coop::kOrrisQuest, coop::kOrrisAgainObjective, true);
            }
        }
        EvaluatePackage(orris);
        LOG_INFO("Companions: Orris %s", walks ? "walks with everyone" : "is for hire again");
    }

    // sentOff: by a line, whose script has already ended the job
    void Companions::EndGuard(uint32_t id, bool sentOff, const char* why)
    {
        if (m_guards.erase(id) == 0)
            return;
        if (!sentOff)
        {
            SetHired(id, false);
            SetScriptVar(coop::kFreesideQuest, coop::kGuardsNowVar,
                (std::max)(0.0, ScriptVarOf(coop::kFreesideQuest, coop::kGuardsNowVar) - 1));
        }
        TESObjectREFR* ref = LookupRef(id);
        if (ref)
        {
            DropPackage(ref);
            InPlayersFaction(ref, false);
            EvaluatePackage(ref);
        }
        LOG_INFO("Companions: bodyguard %s (%08X) is for hire again (%s)", ref ? Name(ref) : "?", id, why);
    }

    void Companions::UpdateGuards(coop::Coop& coop, const StandIns& standIns, bool look)
    {
        for (const GuardLineRan& g : std::exchange(g_guardLines, {}))
        {
            if (!g.line.hired)
                EndGuard(g.line.ref, true, "sent off");
            else if (g.player == coop::kHostPlayerId)
                m_guards.erase(g.line.ref);
            else if (standIns.Character(g.player))
            {
                m_guards[g.line.ref] = g.player;
                look = true;
                LOG_INFO("Companions: %s hired bodyguard %08X", coop.NameOf(g.player).c_str(), g.line.ref);
            }
        }
        if (!look)
            return;
        for (const auto& [id, player] : std::map<uint32_t, uint8_t>(m_guards))
        {
            TESObjectREFR* ref = LookupRef(id);
            TESObjectREFR* leader = standIns.Character(player);
            coop::Pose at;
            if (!ref || IsDead(ref))
                EndGuard(id, false, "dead");
            else if (!coop.Remotes().count(player))
                EndGuard(id, false, "their player has gone");
            else if (coop.PlayerPose(player, at) && !coop::GuardStays(at.space, Indoors(at.space)))
                EndGuard(id, false, "their player left Freeside");
            else
            {
                // the host leaving through a gate, or the guard's own package, ends every guard's job
                if (ScriptVarOf(id, coop::kGuardHiredVar) != 1)
                {
                    SetHired(id, true);
                    SetScriptVar(coop::kFreesideQuest, coop::kGuardsNowVar, (std::max)(
                        ScriptVarOf(coop::kFreesideQuest, coop::kGuardsNowVar), static_cast<double>(m_guards.size())));
                    LOG_INFO("Companions: bodyguard %s (%08X) stays with %s", Name(ref), id, coop.NameOf(player).c_str());
                }
                // no character: switched off for a moment, as when the host leaves the world the friend is in
                if (!leader || InCombat(ref))
                    continue;
                // by itself an NPC joins a fight only in the moment it first notices somebody who is in one
                if (TESObjectREFR* attacker = AttackerOf(leader, ref))
                {
                    AttackThief(ref, attacker);
                    LOG_INFO("Companions: bodyguard %s (%08X) helps %s against %s (%08X)", Name(ref), id,
                        coop.NameOf(player).c_str(), Name(attacker), RefId(attacker));
                    continue;
                }
                TESForm* package = PackageFor(player, leader);
                if (package && CurrentPackage(ref) != package->refID)
                {
                    InPlayersFaction(ref, true);
                    GivePackage(ref, package);
                }
            }
        }
    }

    void Companions::Release(uint32_t id, const char* why)
    {
        if (m_assigned.erase(id) == 0)
            return;
        TESObjectREFR* ref = LookupRef(id);
        if (ref)
            DropPackage(ref);
        LOG_INFO("Companions: %s (%08X) follows the host again (%s)", ref ? Name(ref) : "?", id, why);
    }

    void Companions::ReleaseAll()
    {
        while (!m_assigned.empty())
            Release(m_assigned.begin()->first, "co-op over");
        while (!m_guards.empty())
            EndGuard(m_guards.begin()->first, false, "co-op over");
        g_guardLines.clear();
        m_guardVars.clear();
        m_packages.clear();
        m_known.clear();
    }

    void Companions::Update(coop::Coop& coop, const StandIns& standIns, uint32_t now)
    {
        if (coop.GetRole() != coop::Role::Host || !coop.InGame())
        {
            if (!m_assigned.empty() || !m_known.empty() || !m_guards.empty() || !g_guardLines.empty())
                ReleaseAll();
            return;
        }
        for (const coop::Coop::CompanionOrderFrom& o : coop.TakeCompanionOrders())
        {
            TESObjectREFR* ref = LookupRef(o.order.ref);
            if (!ref || !IsTeammate(ref))
                continue;
            if (o.order.order == net::CompanionOrderKind::FollowMe)
                Follow(o.order.ref, o.playerId, coop, standIns);
            else
            {
                Release(o.order.ref, "told to wait");
                SetWaiting(ref, true);
                LOG_INFO("Companions: %s told %s (%08X) to wait", coop.NameOf(o.playerId).c_str(), Name(ref), o.order.ref);
            }
            m_nextLook = now;
        }
        bool look = coop::IsDue(now, m_nextLook);
        UpdateGuards(coop, standIns, look);
        if (!m_guardVars.empty())
            coop.SendScriptVars(std::exchange(m_guardVars, {}));
        if (!look)
            return;
        m_nextLook = now + kLookMs;

        if (!m_assigned.empty() && CompanionWheelOpen())
        {
            uint32_t nearest = 0;
            float best = 400;
            coop::Pose me, at;
            for (const auto& [id, player] : m_assigned)
                if (GetPose(Player(), me) && GetPose(LookupRef(id), at) && at.space == me.space)
                    if (float d = std::hypot(at.x - me.x, at.y - me.y); d < best)
                    {
                        best = d;
                        nearest = id;
                    }
            if (nearest)
                Release(nearest, "our player took it back");
        }

        std::vector<net::CompanionState> states;
        std::set<uint32_t> now_;
        for (uint32_t id : Teammates())
        {
            TESObjectREFR* ref = LookupRef(id);
            if (!ref || IsDead(ref) || !net::IsSharedRef(id) || states.size() >= net::kMaxCompanions)
                continue;
            now_.insert(id);
            auto a = m_assigned.find(id);
            if (a == m_assigned.end() && !m_known.count(id) && m_lineFrom && now - m_lineAt < kHireMs)
            {
                Follow(id, m_lineFrom, coop, standIns);
                a = m_assigned.find(id);
            }
            if (a != m_assigned.end())
            {
                TESObjectREFR* leader = standIns.Character(a->second);
                auto p = m_packages.find(a->second);
                if (!leader)
                {
                    Release(id, "their player has gone");
                    a = m_assigned.end();
                }
                else if (p == m_packages.end() || p->second.target != RefId(leader))
                    Follow(id, a->second, coop, standIns);
                else if (uint32_t doing = InCombat(ref) || !p->second.form ? 0 : CurrentPackage(ref);
                    doing && doing != p->second.form->refID)
                {
                    GivePackage(ref, p->second.form);
                    LOG_DEBUG("Companions: %s (%08X) was doing %08X; following %s again", Name(ref), id, doing,
                        coop.NameOf(a->second).c_str());
                }
            }
            uint8_t leader = a != m_assigned.end() ? a->second : IsWaiting(ref) ? net::kCompanionWaiting :
                coop::kHostPlayerId;
            states.push_back({id, leader});
        }
        std::vector<uint32_t> gone;
        for (const auto& [id, player] : m_assigned)
            if (!now_.count(id))
                gone.push_back(id);
        for (uint32_t id : gone)
            Release(id, "left the party");
        m_known = std::move(now_);
        coop.SetCompanions(states);
    }
}
