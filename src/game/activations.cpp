// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/activations.h"

#include "coop/clock.h"
#include "coop/locks.h"
#include "coop/quests.h"
#include "game/box_answers.h"
#include "game/game.h"
#include "game/progress.h"
#include "log.h"

#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"

#include <map>

namespace game
{
    namespace
    {
        constexpr uint32_t kHoldRewardsMs = 3000;

        const char* QuestCommandName(net::QuestCommandKind kind)
        {
            switch (kind)
            {
            case net::QuestCommandKind::SetStage: return "SetStage";
            case net::QuestCommandKind::ShowObjective: return "SetObjectiveDisplayed";
            case net::QuestCommandKind::CompleteObjective: return "SetObjectiveCompleted";
            case net::QuestCommandKind::CompleteQuest: return "CompleteQuest";
            }
            return "?";
        }
    }

    void Activations::Install(coop::Coop& coop, Progress& progress)
    {
        m_coop = &coop;
        m_progress = &progress;
    }

    bool Activations::Ours(uint32_t id)
    {
        if (m_loadOrder.empty())
            m_loadOrder = LoadOrder();
        return coop::HostRunsQuestsOf(id, m_loadOrder, m_coop->QuestMods());
    }

    void Activations::Replay(const net::ActivatorUse& use)
    {
        bool host = m_coop->GetRole() == coop::Role::Host;
        std::string who = m_coop->NameOf(use.player);
        TESObjectREFR* ref = Ours(use.ref) ? LookupRef(use.ref) : nullptr;
        bool ok = UsedLikeActivator(ref);
        if (ok && host)
        {
            coop::Pose them, it;
            ok = m_coop->PlayerPose(use.player, them) && GetPose(ref, it) && coop::Within(them, it, LoadedReach());
        }
        if (!ok)
        {
            auto own = m_ownUses.find(use.ref);
            if (uint32_t ago = own != m_ownUses.end() ? GetTickCount() - own->second : UINT32_MAX; ago < 10000)
            {
                LOG_INFO("Activations: %s used %08X, which we used %.1f s before and have left: nothing to run",
                    who.c_str(), use.ref, ago / 1000.0);
                return;
            }
            ++m_refused;
            LOG_WARN("Activations: %s used %08X: not an activator %shere; not run", who.c_str(), use.ref,
                host ? "near them " : "");
            return;
        }
        std::vector<Item> before, after;
        bool counted = Contents(Player(), before);
        int32_t xp = PlayerXp(), karma = PlayerKarma();
        HoldRewardsFrom(ref, kHoldRewardsMs);
        OthersSearchUse(ref, use.player);
        ReplayFor(use.player);
        HoldPlayerEffects(true);
        DialogueLineRunning(true);
        ActivateAsPlayer(ref);
        DialogueLineRunning(false);
        HoldPlayerEffects(false);
        ++m_replayed;
        int putBack = 0;
        if (counted && Contents(Player(), after))
        {
            std::map<uint32_t, int32_t> change;
            for (const Item& i : after)
                change[i.id] += i.count;
            for (const Item& i : before)
                change[i.id] -= i.count;
            for (auto& [id, delta] : change)
                if (delta)
                {
                    ChangeItem(Player(), id, -delta);
                    ++putBack;
                }
        }
        int gear = GiveBackAfterReplay();
        int32_t gainedXp = PlayerXp() - xp, gainedKarma = PlayerKarma() - karma;
        if ((gainedXp || gainedKarma) && m_progress)
        {
            m_progress->Expect(gainedXp, gainedKarma);
            LOG_WARN("Activations: %s's use still gave us %d XP, %d karma (kept, not shared)", who.c_str(), gainedXp,
                gainedKarma);
        }
        LOG_INFO("Activations: %s used %08X; ours activated as our player (%d item kinds put back, %d gear lockers' "
            "give-backs done for ours)", who.c_str(), use.ref, putBack, gear);
        if (host)
            m_coop->SendActivatorUse(use);
    }

    bool Activations::HostsQuest(uint32_t quest)
    {
        return Ours(quest) && !coop::IsPerPlayerQuest(quest, m_loadOrder);
    }

    // A friend's quest command, checked against the host's game: from a script of the game's that names the quest,
    // run by something near the friend when it ran on a placed reference, for a stage or objective the quest has
    coop::QuestCommandCheck Activations::Check(const coop::Coop::QuestCommandFrom& q)
    {
        const net::QuestCommand& c = q.command;
        coop::QuestCommandCheck k;
        TESForm* script = c.script ? LookupForm(c.script) : nullptr;
        k.scriptHere = script && script->typeID == kFormType_Script;
        k.scriptNamesQuest = k.scriptHere && ScriptNamesForm(c.script, c.quest);
        k.placedSource = c.source != 0;
        if (k.placedSource)
        {
            TESObjectREFR* source = LookupRef(c.source);
            k.sourceHere = source != nullptr;
            k.hostNpcs = source && IsActor(source) && !c.onActivate;
            k.sourceRunsScript = source && ScriptOfRef(source) == c.script;
            coop::Pose them, it;
            k.nearby = source && m_coop->PlayerPose(q.playerId, them) && GetPose(source, it) &&
                coop::Within(them, it, LoadedReach());
        }
        QuestInfo info;
        if (c.kind == net::QuestCommandKind::SetStage)
            k.partOfQuest = QuestHasStage(c.quest, static_cast<uint8_t>(c.number));
        else if (c.kind == net::QuestCommandKind::CompleteQuest)
            k.partOfQuest = true;
        else if (ReadQuest(c.quest, info))
            for (const auto& o : info.objectives)
                k.partOfQuest = k.partOfQuest || o.first == c.number;
        return k;
    }

    void Activations::RunQuestCommandOf(const coop::Coop::QuestCommandFrom& q, uint32_t now)
    {
        const net::QuestCommand& c = q.command;
        std::string who = m_coop->NameOf(q.playerId);
        const char* skipped = nullptr;
        bool done = false;
        if (!HostsQuest(c.quest))
            skipped = "not a quest the host runs";
        else if (!m_questGate.Take(q.playerId, now))
            skipped = "too many this second";
        else if (!(skipped = coop::RefuseQuestCommand(Check(q))))
        {
            FinishFriendsSurgery(c);
            done = RunQuestCommand(c, &skipped);
        }
        if (done)
            ++m_questRun;
        else
            ++m_refused;
        LOG_INFO("Quests: %s's script %08X on %08X did %s %08X %u %u: %s", who.c_str(), c.script, c.source,
            QuestCommandName(c.kind), c.quest, c.number, c.on, done ? "done here" : skipped ? skipped :
            "the game didn't");
    }

    void Activations::RunQuestCommands(uint32_t now)
    {
        for (const coop::Coop::QuestCommandFrom& q : m_coop->TakeQuestCommands())
            RunQuestCommandOf(q, now);
    }

    // A friend's answer to a script's box: that script runs here as if we had given it (game/box_answers.h)
    void Activations::RunBoxAnswers(uint32_t now)
    {
        for (const coop::Coop::BoxAnswerFrom& a : m_coop->TakeBoxAnswers())
        {
            TESObjectREFR* ref = Ours(a.answer.ref) ? LookupRef(a.answer.ref) : nullptr;
            coop::Pose them, it;
            bool close = ref && m_coop->PlayerPose(a.playerId, them) && GetPose(ref, it) &&
                coop::Within(them, it, LoadedReach());
            const char* refused = !close ? "they aren't near it" : !m_answerGate.Take(a.playerId, now) ?
                "too many this second" : RefuseBoxAnswer(ref, a.answer);
            if (!refused && !GiveBoxAnswer(a.playerId, a.answer))
                refused = "someone else has just answered it";
            if (refused)
                ++m_refused;
            LOG_INFO("Boxes: %s pressed button %u on %08X (script %08X, %zu variables, %zu questions about them): %s",
                m_coop->NameOf(a.playerId).c_str(), a.answer.button, a.answer.ref, a.answer.script, a.answer.own.size(),
                a.answer.facts.size(), refused ? refused : "to be run here");
        }
        RunAnsweredScripts();
        for (const auto& [player, answer] : TakeUnrunAnswers())
            for (const net::QuestCommand& c : answer.commands)
                RunQuestCommandOf({player, c}, now);
    }

    void Activations::Update(uint32_t now)
    {
        if (!m_coop)
            return;
        bool in = m_coop->InGame();
        bool friendIn = in && m_coop->GetRole() == coop::Role::Friend;
        if (in != m_keeping)
        {
            KeepActivations(in);
            m_keeping = in;
        }
        if (friendIn != m_sendingQuestCommands)
        {
            if (friendIn)
                SendQuestCommandsOf([this](uint32_t quest) { return HostsQuest(quest); });
            else
                SendQuestCommandsOf(nullptr);
            m_sendingQuestCommands = friendIn;
        }
        SetBoxRole(!in ? BoxRole::None : friendIn ? BoxRole::Friend : BoxRole::Host);
        if (!in)
            return;
        if (friendIn)
        {
            for (const net::QuestCommand& c : TakeQuestCommands())
                m_coop->SendQuestCommand(c);
            for (const net::BoxAnswer& a : TakeBoxAnswers())
            {
                m_coop->SendBoxAnswer(a);
                LOG_INFO("Boxes: we pressed button %u on %08X (script %08X); told the host, with %zu quest commands",
                    a.button, a.ref, a.script, a.commands.size());
            }
        }
        else if (m_coop->GetRole() == coop::Role::Host)
        {
            RunQuestCommands(now);
            RunBoxAnswers(now);
        }
        UpdateOwnUseLock(now, InDialogue());
        for (uint32_t ref : TakeActivations())
        {
            if (!Ours(ref))
                continue;
            ++m_used;
            LOG_INFO("Activations: we used %08X", ref);
            std::erase_if(m_ownUses, [&](const auto& u) { return now - u.second > 10000; });
            m_ownUses[ref] = now;
            m_coop->SendActivatorUse({0, ref});
        }
        for (const net::ActivatorUse& use : m_coop->TakeActivatorUses())
            Replay(use);
        if (coop::IsDue(now, m_nextLog))
        {
            if (m_nextLog && (m_used || m_replayed || m_refused || m_questRun))
                LOG_INFO("Activations: %u used here, %u run for others, %u friends' quest commands run, %u refused",
                    m_used, m_replayed, m_questRun, m_refused);
            m_nextLog = now + 60000;
            m_used = m_replayed = m_refused = m_questRun = 0;
        }
    }
}
