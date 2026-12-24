// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/quests.h"

#include "coop/clock.h"
#include "coop/desync.h"
#include "coop/implants.h"
#include "coop/quests.h"
#include "coop/searches.h"
#include "game/addresses.h"
#include "game/box_answers.h"
#include "game/game.h"
#include "game/npcs.h"
#include "game/internal.h"
#include "game/friend_progress.h"
#include "game/script_vars.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace game
{
    namespace
    {
        constexpr uint32_t kLookMs = 1000;
        constexpr size_t kResendPerLook = 16;
        constexpr uint32_t kQuietAfterJoinMs = 10000;
        bool g_lookNow = false;
        constexpr uint32_t kSwitchedResendMs = 10000;

        net::QuestState ToState(const QuestInfo& q)
        {
            net::QuestState s;
            s.quest = q.id;
            s.flags = q.flags;
            s.stage = q.stage;
            s.done = q.done;
            for (auto& [id, status] : q.objectives)
                s.objectives.push_back({id, static_cast<uint8_t>(status & 3)});
            return s;
        }

        bool Started(const QuestInfo& q)
        {
            return (q.flags & (coop::kQuestRunning | coop::kQuestCompleted | coop::kQuestShown | coop::kQuestFailed)) ||
                !q.done.empty();
        }
    }

    void Quests::Stop()
    {
        if (size_t putBack = PutBackQuestScripts())
            LOG_INFO("Quests: put back %zu quest scripts", putBack);
        m_detachedAll = false;
        m_notedOwn = false;
        NoteFriendProgress(nullptr);
        m_notingProgress = false;
        m_prints.clear();
        m_loadOrder.clear();
        m_joins = 0;
        m_switched.clear();
        m_vars.clear();
        m_varsKnown = false;
        m_varRefs.clear();
        m_askVars = true;
        ForgetHosts();
        m_ownVars.clear();
    }

    // Every condition of a dialogue line is checked in the talking player's game, many of them against a quest
    // script's variables, which only the host's game sets. Sent when they change, and all of them to a friend whose
    // game has just come in or loaded a save. Not again and again: a friend's own object scripts set some too, and
    // an old value sent again would undo that.
    void Quests::SendVars(coop::Coop& coop)
    {
        std::vector<net::ScriptVar> now, changed;
        ReadQuestScriptVars([](uint32_t id, const void* c) {
            auto* q = static_cast<const Quests*>(c);
            return coop::SharesVariablesOf(id, q->m_loadOrder, *q->m_questMods); }, this, now);
        for (const net::ScriptVar& v : now)
        {
            if (coop::IsOwnImplantVar(v.form, v.var))
                continue;
            if (coop::IsSearchVar(v.form, v.var))
                continue;   // each player's own: UpdateSearches
            auto [it, isNew] = m_vars.try_emplace({v.form, v.var}, v.bits);
            if (!isNew && it->second == v.bits && m_varsKnown)
                continue;
            it->second = v.bits;
            changed.push_back(v);
        }
        m_varsKnown = true;
        if (!changed.empty() && !coop.Remotes().empty())
        {
            coop.SendScriptVars(changed);
            m_varsSent += static_cast<uint32_t>(changed.size());
        }
    }

    void Quests::AnswerVarAsks(coop::Coop& coop)
    {
        for (uint8_t player : coop.TakeScriptVarAsks())
        {
            std::vector<net::ScriptVar> all;
            for (const auto& [at, bits] : m_vars)
                all.push_back({at.first, at.second, bits});
            size_t quests = all.size();
            for (uint32_t ref : m_varRefs)
                ReadScriptVars(LookupRef(ref), all);
            all.erase(std::remove_if(all.begin(), all.end(), [](const net::ScriptVar& v) {
                return coop::IsSearchVar(v.form, v.var); }), all.end());
            SearchVarsAsked(player);
            coop.SendScriptVars(all, player);
            LOG_INFO("Quests: sent %s all script variables (%zu of quests, %zu of characters and objects)",
                coop.NameOf(player).c_str(), quests, all.size() - quests);
        }
    }

    void Quests::ShareVars(coop::Coop& coop, std::vector<net::ScriptVar> changed)
    {
        changed.erase(std::remove_if(changed.begin(), changed.end(), [](const net::ScriptVar& v) {
            return coop::IsSearchVar(v.form, v.var); }), changed.end());
        if (changed.empty())
            return;
        for (const net::ScriptVar& v : changed)
        {
            m_varRefs.insert(v.form);
            LOG_DEBUG("Quests: a line set %08X's variable %u; sent to friends", v.form, v.var);
        }
        coop.SendScriptVars(changed);
        m_varsSent += static_cast<uint32_t>(changed.size());
    }

    void Quests::Enables(coop::Coop& coop, uint32_t now, bool host)
    {
        std::vector<EnableChange> changes = TakeEnables();
        if (m_loadOrder.empty())
            m_loadOrder = LoadOrder();
        auto ours = [&](uint32_t ref) { return coop::HostRunsQuestsOf(ref, m_loadOrder, coop.QuestMods()); };
        if (host)
        {
            std::vector<net::RefEnable> send;
            for (const EnableChange& c : changes)
            {
                if (!ours(c.ref))
                    continue;
                m_switched[c.ref] = c.enabled;
                send.push_back({c.ref, c.enabled});
            }
            if (coop::IsDue(now, m_nextSwitchedResend))
            {
                m_nextSwitchedResend = now + kSwitchedResendMs;
                for (auto& [ref, enabled] : m_switched)
                    send.push_back({ref, enabled});
            }
            if (!send.empty())
            {
                coop.SendRefEnables(send);
                m_enablesSent += static_cast<uint32_t>(send.size());
            }
            return;
        }
        for (const net::RefEnable& e : coop.TakeRefEnables())
        {
            TESObjectREFR* ref = ours(e.ref) ? LookupRef(e.ref) : nullptr;
            if (!ref || IsEnabled(ref) == e.enabled)
                continue;
            // off because a copy of the host's stands for it: on, there would be two for a moment, every resend
            if (e.enabled && m_npcs && m_npcs->SwitchedOffForCopy(e.ref))
                continue;
            SetEnabled(ref, e.enabled);
            ++m_enablesSet;
            LOG_DEBUG("Quests: %08X switched %s (as on the host)", e.ref, e.enabled ? "on" : "off");
        }
        TakeEnables();
    }

    void Quests::Update(coop::Coop& coop, uint32_t now)
    {
        if (!coop.InGame())
        {
            if (m_detachedAll || !m_prints.empty())
                Stop();
            return;
        }
        bool host = coop.GetRole() == coop::Role::Host;
        m_questMods = &coop.QuestMods();
        if (!m_notedOwn)
        {
            m_notedOwn = true;
            if (m_loadOrder.empty())
                m_loadOrder = LoadOrder();
            NoteOwnQuests([](uint32_t id, const void* c) {
                return coop::IsPerPlayerQuest(id, static_cast<const Quests*>(c)->m_loadOrder); }, this);
        }
        Progress(coop, now, host);
        if (host)
            Host(coop, now);
        else
            Friend(coop, now);
        Enables(coop, now, host);
        // often: the talking player's next options are checked against these, right after a line that adds one
        if (coop::IsDue(now, m_nextImplantLook))
        {
            m_nextImplantLook = now + 250;
            SetOwnImplants();
        }

        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && (m_looks || m_set))
                LOG_INFO("Quests: %u looks, %.3f ms on average; %u quest updates sent, %u set here; %u things "
                    "switched on or off sent, %u set here", m_looks, m_looks ? m_lookMs / m_looks : 0.0, m_sent, m_set,
                    m_enablesSent, m_enablesSet);
            if (m_nextLog && (m_varsSent || m_varsSet))
                LOG_INFO("Quests: %u script variables sent, %u set here", m_varsSent, m_varsSet);
            m_varsSent = m_varsSet = 0;
            m_nextLog = now + 60000;
            m_lookMs = 0;
            m_looks = m_sent = m_set = m_enablesSent = m_enablesSet = 0;
        }
    }

    // What a friend does to the world's objects counts for the host's quests as if the host's player had done it
    void Quests::Progress(coop::Coop& coop, uint32_t now, bool host)
    {
        auto takes = [this](uint32_t quest) {
            return coop::TakesFriendProgress(quest, m_loadOrder, *m_questMods);
        };
        if (!host)
        {
            if (!m_notingProgress && m_detachedAll)
            {
                m_notingProgress = true;
                NoteFriendProgress(takes);
            }
            for (const net::QuestProgress& p : TakeFriendProgress())
            {
                if (!p.ref && !coop::IsDue(now, m_quietUntil))
                    continue;   // our things put back after joining, not found
                if (coop::RunsForFriend(p.script, m_loadOrder))
                    continue;   // the host's game runs that area itself (UpdateAreas)
                if (coop::WaitsForHost(p.script, m_loadOrder))
                {
                    LOG_INFO("Quests: script %08X on %08X ran here; it counts once the host has been there", p.script,
                        p.ref);
                    continue;
                }
                coop.SendQuestProgress(p);
                LOG_INFO("Quests: script %08X on %08X set %zu quest variables here; told the host", p.script, p.ref,
                    p.vars.size());
            }
            return;
        }
        for (const auto& [player, p] : coop.TakeQuestProgress())
        {
            std::vector<net::ScriptVar> values;
            ProgressResult result = coop::WaitsForHost(p.script, m_loadOrder) ||
                coop::RunsForFriend(p.script, m_loadOrder) ? ProgressResult::Refused :
                ApplyFriendProgress(p, takes, values);
            LOG_INFO("Quests: %s did what script %08X on %08X looks for (%zu quest variables): %s",
                coop.NameOf(player).c_str(), p.script, p.ref, p.vars.size(), result == ProgressResult::Done ? "counted" :
                result == ProgressResult::Already ? "already counted here" : "REFUSED");
            for (const net::ScriptVar& v : values)
                LOG_DEBUG("Quests:   %08X's variable %u", v.form, v.var);
            if (!values.empty())
                coop.SendScriptVars(values, player);
            g_lookNow = g_lookNow || result == ProgressResult::Done;
        }
    }

    void LookAtQuestsNow() { g_lookNow = true; }

    void Quests::Host(coop::Coop& coop, uint32_t now)
    {
        if (!coop::IsDue(now, m_nextLook) && !g_lookNow)
            return;
        g_lookNow = false;
        m_nextLook = now + kLookMs;
        LARGE_INTEGER start, end, freq;
        QueryPerformanceCounter(&start);
        std::vector<std::pair<uint32_t, uint32_t>> prints;
        prints.reserve(m_prints.size());
        QuestFingerprints(prints);
        std::vector<net::QuestState> send;
        bool everything = coop.Joins() != m_joins;
        if (m_loadOrder.empty())
            m_loadOrder = LoadOrder();
        m_joins = coop.Joins();
        for (size_t i = 0; i < prints.size(); ++i)
        {
            bool changed = i >= m_prints.size() || m_prints[i] != prints[i];
            bool again = !prints.empty() && i >= m_resendAt && i < m_resendAt + kResendPerLook;
            if ((!changed && !everything && !again) ||
                !coop::HostRunsQuestsOf(prints[i].first, m_loadOrder, coop.QuestMods()))
                continue;
            QuestInfo q;
            if (ReadQuest(prints[i].first, q) && (Started(q) || (changed && i < m_prints.size())))
                send.push_back(ToState(q));
        }
        m_resendAt = m_resendAt + kResendPerLook >= prints.size() ? 0 : m_resendAt + kResendPerLook;
        m_prints = std::move(prints);
        if (!send.empty())
        {
            coop.SendQuestStates(send);
            m_sent += static_cast<uint32_t>(send.size());
        }
        SendVars(coop);
        AnswerVarAsks(coop);
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&freq);
        m_lookMs += 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
        ++m_looks;
    }

    // The host's scorpion quest lets only the host's own suit speak and help again.
    void Quests::EndSuitQuiet(uint32_t now)
    {
        for (size_t i = 0; i < m_loadOrder.size(); ++i)
        {
            if (_stricmp(m_loadOrder[i].c_str(), "OldWorldBlues.esm") != 0)
                continue;
            uint32_t id = static_cast<uint32_t>(i << 24) | coop::kStealthSuitQuest;
            bool set = false;
            for (const auto& [var, value] : QuestVariables(id))
                set = set || (var == coop::kSuitQuietVar && value != 0);
            if (coop::SuitQuietEnds(set, now, m_suitQuietSince) && WriteScriptVar(LookupForm(id), coop::kSuitQuietVar, 0))
                LOG_INFO("Quests: our stealth suit was told to be quiet, and works again");
            return;
        }
    }

    void Quests::Friend(coop::Coop& coop, uint32_t now)
    {
        if (!m_detachedAll)
        {
            m_loadOrder = LoadOrder();
            size_t detached = DetachQuestScripts([](uint32_t id, const void* c) {
                auto* q = static_cast<const Quests*>(c);
                return coop::HostRunsQuestsOf(id, q->m_loadOrder, *q->m_questMods); }, this);
            m_detachedAll = true;
            m_quietUntil = now + kQuietAfterJoinMs;
            LOG_INFO("Quests: detached %zu quest scripts (the host's game runs the story)", detached);
        }

        if (m_askVars)
        {
            m_askVars = false;
            coop.TakeScriptVars();   // from before the save we have loaded since
            coop.AskScriptVars();
        }
        std::vector<net::ScriptVar> told = LateScriptVars();
        for (const net::ScriptVar& v : coop.TakeScriptVars())
            told.push_back(v);
        for (const net::ScriptVar& v : told)
        {
            TESForm* form = LookupForm(v.form);
            bool quest = form && (form->typeID == kFormType_TESQuest || form->typeID == kFormType_TESGlobal);
            if (quest && (coop::IsOwnImplantVar(v.form, v.var) ||
                !coop::SharesVariablesOf(v.form, m_loadOrder, coop.QuestMods())))
                continue;
            if (!quest && KeepVarForLater(v))
                continue;
            if (!quest)
                form = m_npcs && m_npcs->OurRefOf(v.form) ? m_npcs->OurRefOf(v.form) :
                    net::IsMadeWhilePlaying(v.form) ? nullptr : LookupRef(v.form);
            if (form && (!quest || v.form != m_labKeep) && WriteScriptVar(form, v.var, v.bits))
                ++m_varsSet;
            OwnSearchTold(v.form, v.var, v.bits);
            if (quest && !coop::IsSearchVar(v.form, v.var))   // each player's own: not compared
                m_hostVars[{v.form, v.var}] = v.bits;
        }

        if (coop::IsDue(now, m_nextSuitLook))
        {
            m_nextSuitLook = now + 1000;
            EndSuitQuiet(now);
        }

        bool quiet = !coop::IsDue(now, m_quietUntil);
        for (const net::QuestState& host : coop.TakeQuestStates())
        {
            QuestInfo mine;
            if (!coop::HostRunsQuestsOf(host.quest, m_loadOrder, coop.QuestMods()) || !ReadQuest(host.quest, mine))
                continue;
            net::QuestState before = ToState(mine);
            m_hostQuests[host.quest] = host;
            if (before == host || host.quest == m_labKeep)
                continue;
            int commands = 0;
            for (const net::QuestObjective& o : host.objectives)
            {
                uint8_t was = 0;
                for (const net::QuestObjective& b : before.objectives)
                    if (b.id == o.id)
                        was = b.status;
                if ((o.status & 1) != (was & 1))
                    commands += ShowObjective(host.quest, o.id, (o.status & 1) != 0);
                if ((o.status & 2) != (was & 2))
                    commands += CompleteObjective(host.quest, o.id, (o.status & 2) != 0);
            }
            coop::QuestNews news = coop::CompareQuest(before, host);
            if (news.completed)
                commands += CompleteQuest(host.quest);
            QuestInfo q;
            q.id = host.quest;
            q.flags = host.flags;
            q.stage = host.stage;
            q.done = host.done;
            for (const net::QuestObjective& o : host.objectives)
                q.objectives.push_back({o.id, o.status});
            WriteQuest(q);
            ++m_set;
            QuestInfo after;
            ReadQuest(host.quest, after);
            net::QuestState now = ToState(after);
            LOG_DEBUG("Quests: %08X %s set to the host's (flags %02X -> %02X, stage %u -> %u, %zu -> %zu stages done, "
                "%d game commands)%s", host.quest, mine.name.c_str(), before.flags, host.flags, before.stage, host.stage,
                before.done.size(), host.done.size(), commands, now == host ? "" : "; STILL DIFFERS");
            if (!(now == host))
            {
                std::string mineText, hostText;
                for (auto& o : now.objectives)
                    mineText += std::to_string(o.id) + ":" + std::to_string(o.status) + " ";
                for (auto& o : host.objectives)
                    hostText += std::to_string(o.id) + ":" + std::to_string(o.status) + " ";
                LOG_DEBUG("Quests:   ours flags %02X stage %u done %zu objectives [%s]; host's flags %02X stage %u done "
                    "%zu objectives [%s]", now.flags, now.stage, now.done.size(), mineText.c_str(), host.flags,
                    host.stage, host.done.size(), hostText.c_str());
            }
            if (!quiet && news.failed)
            {
                std::string name = QuestName(host.quest);
                if (!name.empty())
                    Notify(("Quest failed: " + name).c_str());
            }
        }
        if (!quiet)
            CheckDesyncs(coop, now);
    }

    // Our quests and their scripts' variables against what the host's game last said of them. A variable our game
    // moves by itself between two looks is a timer or a counter: not compared.
    void Quests::CheckDesyncs(coop::Coop& coop, uint32_t now)
    {
        constexpr uint32_t kEveryMs = 5000;
        if (!coop::IsDue(now, m_nextCheck))
            return;
        m_nextCheck = now + kEveryMs;
        LARGE_INTEGER start, end, freq;
        QueryPerformanceCounter(&start);
        char text[200];
        for (const auto& [id, host] : m_hostQuests)
        {
            QuestInfo mine;
            if (coop::IsOwnValue(id, "", m_loadOrder) || !ReadQuest(id, mine))
                continue;
            net::QuestState ours = ToState(mine);
            if (ours == host)
                continue;
            size_t objectives = 0;
            for (const net::QuestObjective& o : host.objectives)
                if (std::none_of(ours.objectives.begin(), ours.objectives.end(),
                    [&](const net::QuestObjective& m) { return m.id == o.id && m.status == o.status; }))
                    ++objectives;
            snprintf(text, sizeof(text), "stage %u here, %u in the host's game (flags %02X, %02X; %zu objectives differ)",
                ours.stage, host.stage, ours.flags, host.flags, objectives);
            coop.SawDesync({coop::DesyncKind::Quest, id, coop::DesyncAspect::Stage, text, " (" + mine.name + ")"});
        }

        std::vector<net::ScriptVar> vars;
        ReadQuestScriptVars([](uint32_t id, const void* c) {
            auto* q = static_cast<const Quests*>(c);
            return coop::SharesVariablesOf(id, q->m_loadOrder, *q->m_questMods); }, this, vars);
        std::map<uint32_t, std::string> differ;   // by quest: one line each
        for (const net::ScriptVar& v : vars)
        {
            const std::pair<uint32_t, uint32_t> at{v.form, v.var};
            auto [last, isNew] = m_ourVars.try_emplace(at, v.bits);
            bool moved = isNew || last->second != v.bits;
            last->second = v.bits;
            auto host = m_hostVars.find(at);
            if (moved || host == m_hostVars.end() || host->second == v.bits)
                continue;
            double a, b;
            memcpy(&a, &v.bits, 8);
            memcpy(&b, &host->second, 8);
            if (a == b)
                continue;
            auto own = m_ownVars.find(at);
            std::string name;
            if (own == m_ownVars.end() || !own->second)
                name = ScriptVarName(LookupForm(v.form), v.var);
            if (own == m_ownVars.end())
                own = m_ownVars.emplace(at, coop::IsOwnValue(v.form, name, m_loadOrder)).first;
            if (own->second)
                continue;
            std::string& line = differ[v.form];
            if (line.size() > 120)
                continue;
            snprintf(text, sizeof(text), "%s%s %g here, %g in the host's game", line.empty() ? "" : "; ",
                name.empty() ? std::to_string(v.var).c_str() : name.c_str(), a, b);
            line += text;
        }
        for (const auto& [quest, line] : differ)
            coop.SawDesync({coop::DesyncKind::Variable, quest, coop::DesyncAspect::Stage, line, " (" + QuestName(quest) + ")"});
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&freq);
        if (double ms = 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart; ms > 8)
            LOG_DEBUG("Quests: comparing %zu quests and %zu variables with the host's took %.1f ms", m_hostQuests.size(),
                vars.size(), ms);
    }
}
