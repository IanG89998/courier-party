// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Taken from Sufficingpit29's pull request #10 (https://github.com/Zyrcxies/NewVegasCoop/pull/10) and changed here.

#include "game/body_sync.h"

#include "coop/clock.h"

#include "game/far_interior.h"
#include "game/game.h"
#include "game/npcs.h"
#include "game/ragdoll.h"
#include "log.h"

#include <algorithm>
#include <cmath>

namespace game
{
    namespace
    {
        constexpr uint32_t kSendEveryMs = 100;
        constexpr uint32_t kStillCheckMs = 300;   // a body lying still is looked at less often
        constexpr uint32_t kSettledMs = 1000;
        constexpr float kMoved = 0.5f;
        constexpr uint32_t kFollowMs = 3000;
        constexpr uint32_t kWaitMs = 30000;
        constexpr uint32_t kWatchMs = 1500;
        constexpr uint32_t kUnstableMs = 60000;
        constexpr float kSlid = 5.0f;
        constexpr uint32_t kDropMs = 4000;
        constexpr size_t kMaxKept = 256;

        int CellOf(float v) { return static_cast<int>(std::floor(v / 4096.0f)); }

        bool PhysicsThere(const coop::Pose& player, const coop::Pose& body)
        {
            if (player.space != body.space)
                return false;
            int half = LoadedGrid() / 2;
            return IsInteriorPlace(body.space) || (std::abs(CellOf(player.x) - CellOf(body.x)) <= half &&
                std::abs(CellOf(player.y) - CellOf(body.y)) <= half);
        }

        bool Ragdolls(TESObjectREFR* actor) { return actor && IsActor(actor) && IsDead(actor); }
    }

    float BodySync::Follow::Progress(uint32_t now) const
    {
        return span ? (std::min)(1.0f, static_cast<float>(now - at) / span) : 1.0f;
    }

    bool BodySync::OthersMove(uint32_t ref, uint32_t now) const
    {
        auto it = m_follow.find(ref);
        return it != m_follow.end() && now - it->second.at < 1500;
    }

    bool BodySync::Send(coop::Coop& coop, TESObjectREFR* body, uint32_t ref, Sent& sent, uint32_t now, bool held)
    {
        if (!coop::IsDue(now, sent.nextAt))
            return sent.settled;
        sent.nextAt = now + (sent.settled && !held ? kStillCheckMs : kSendEveryMs);
        net::NpcPose pose;
        if (!ReadRagdollPose(body, pose))
            return sent.settled;
        pose.ref = ref;
        pose.held = held;
        if (sent.pose.quats.empty() || held != sent.pose.held || RagdollPoseChange(pose, sent.pose) > kMoved)
        {
            sent.changedAt = now;
            sent.settled = false;
            coop.SendNpcPose(pose);
            ++m_posesSent;
            sent.pose = std::move(pose);
        }
        else if (!sent.settled && now - sent.changedAt > kSettledMs)
        {
            pose.last = true;
            coop.SendNpcPose(pose);
            ++m_posesSent;
            sent.settled = true;
            LOG_DEBUG("Bodies: %s (%08X) lies still; its pose sent", Name(body), ref);
        }
        return sent.settled;
    }

    void BodySync::Share(coop::Coop& coop, TESObjectREFR* actor, uint32_t ref, const coop::Pose& at, const coop::Pose& me,
        uint32_t now)
    {
        // the dead only: a knocked-over actor falls by each game's own physics
        if (!actor || !IsActor(actor) || !IsDead(actor))
        {
            m_sent.erase(ref);
            return;
        }
        const bool held = m_grabbed == ref;
        if (!PhysicsThere(me, at) || (!held && OthersMove(ref, now)) || InLoadingScreen())
            return;
        Sent& sent = m_sent[ref];
        sent.space = at.space;
        Send(coop, actor, ref, sent, now, held);
    }

    void BodySync::SendToArrivals(coop::Coop& coop)
    {
        for (const auto& [id, remote] : coop.Remotes())
        {
            coop::Pose them;
            if (!remote.motion.Newest(them))
                continue;
            uint32_t& was = m_friendSpaces[id];
            if (was == them.space)
                continue;
            was = them.space;
            int sent = 0;
            for (const auto& [ref, s] : m_sent)
                if (s.space == them.space && !s.pose.quats.empty() && sent < 32)
                {
                    net::NpcPose pose = s.pose;
                    pose.last = true;
                    coop.SendNpcPose(pose);
                    ++m_posesSent;
                    ++sent;
                }
        }
    }

    void BodySync::SendDragged(coop::Coop& coop, const Npcs& npcs, uint32_t now)
    {
        uint32_t ref = m_grabbed ? npcs.HostRefOf(m_grabbed) : 0;
        if (ref && Ragdolls(npcs.OurRefOf(ref)))
        {
            if (ref != m_dragged)
                m_dragSent = {};
            m_dragged = ref;
            m_dragging = true;
            m_draggedUntil = now + kDropMs;
        }
        else
            m_dragging = false;
        if (!m_dragged)
            return;
        m_follow.erase(m_dragged);
        TESObjectREFR* body = npcs.OurRefOf(m_dragged);
        if (!Ragdolls(body))
            m_dragged = 0;
        else if ((Send(coop, body, m_dragged, m_dragSent, now, m_dragging) || coop::IsDue(now, m_draggedUntil)) && !m_dragging)
            m_dragged = 0;
    }

    void BodySync::LeadHere(coop::Coop& coop, const Npcs& npcs, const coop::Pose& me, uint32_t now)
    {
        if (!coop::IsDue(now, m_nextLead))
            return;
        m_nextLead = now + kSendEveryMs;
        std::map<uint32_t, Sent> led;
        for (const auto& [ref, npc] : coop.Npcs())
        {
            coop::Pose at, them;
            auto host = coop.Remotes().find(coop::kHostPlayerId);
            if (!npc.dead || ref == m_dragged || !npc.motion.Sample(now, at) || host == coop.Remotes().end() ||
                !host->second.motion.Newest(them) || PhysicsThere(them, at) || !PhysicsThere(me, at))
                continue;
            bool another = false;
            for (const auto& [id, remote] : coop.Remotes())
                another |= id != coop::kHostPlayerId && id < coop.MyPlayerId() && remote.motion.Newest(them) &&
                    PhysicsThere(them, at);
            TESObjectREFR* body = another ? nullptr : npcs.OurRefOf(ref);
            if (!body || !IsActor(body) || !IsDead(body) || !Is3DLoaded(body))
                continue;
            auto known = m_led.find(ref);
            if (known == m_led.end() && m_follow.count(ref))
                continue;
            Sent& sent = led[ref] = known != m_led.end() ? known->second : Sent{};
            Send(coop, body, ref, sent, now, false);
        }
        m_led.swap(led);
    }

    void BodySync::HoldFriendPoses(const coop::Pose& me, uint32_t now)
    {
        if (!coop::IsDue(now, m_nextHold))
            return;
        m_nextHold = now + 250;
        for (auto it = m_friendPoses.begin(); it != m_friendPoses.end();)
        {
            TESObjectREFR* body = LookupRef(it->first);
            coop::Pose at;
            if (!body || !IsActor(body) || !IsDead(body) || !Is3DLoaded(body) || !GetPose(body, at) ||
                !PhysicsThere(me, at))
            {
                ++it;
                continue;
            }
            Left& left = it->second;
            const void* model = ModelOf(body);
            if (model != left.model && m_grabbed != it->first)
            {
                left.model = model;
                left.heldAt = now;
                Follow& f = m_follow[it->first];
                f.from = f.to = left.pose;
                f.at = now;
                f.shown = f.resting = f.unstable = false;
            }
            it = now - left.heldAt > kWaitMs ? m_friendPoses.erase(it) : std::next(it);
        }
    }

    void BodySync::FollowPoses(const Npcs& npcs, bool host, uint32_t now)
    {
        for (auto it = m_follow.begin(); it != m_follow.end();)
        {
            Follow& f = it->second;
            TESObjectREFR* ours = host ? LookupRef(it->first) : npcs.OurRefOf(it->first);
            if (ours && !IsActor(ours))
                ours = nullptr;
            if (!Ragdolls(ours) || !Is3DLoaded(ours))
            {
                it = now - f.at > kWaitMs ? m_follow.erase(it) : std::next(it);
                continue;
            }
            if (!f.shown)
            {
                f.shown = true;
                f.at = now;
            }
            if (f.resting)
            {
                net::NpcPose here;
                bool slid = ReadRagdollPose(ours, here) && RagdollPoseChange(here, f.to) > kSlid;
                bool ourDoing = m_grabbed == RefId(ours) || IsAttackAction(AnimAction(Player()));
                if (ourDoing || now - f.at > kWatchMs || (slid && host))
                {
                    if (slid && host && !ourDoing)
                        LOG_DEBUG("Bodies: %s (%08X) slid from where the other game left it; settles here", Name(ours),
                            it->first);
                    it = m_follow.erase(it);
                    continue;
                }
                if (slid)
                {
                    f.resting = false;
                    f.unstable = true;
                    f.at = now;
                    f.from = f.to;
                    LOG_DEBUG("Bodies: %s (%08X) slid from where the other game left it; held there", Name(ours), it->first);
                }
                else
                {
                    ++it;
                    continue;
                }
            }
            if (f.unstable && (m_grabbed == RefId(ours) || IsAttackAction(AnimAction(Player()))))
            {
                it = m_follow.erase(it);
                continue;
            }
            if (now - f.at > (f.unstable ? kUnstableMs : kFollowMs))
            {
                ApplyRagdollPose(ours, f.to, true);
                if (f.unstable)
                    it = m_follow.erase(it);
                else
                {
                    f.resting = true;
                    f.at = now;
                    ++it;
                }
                continue;
            }
            net::NpcPose shown;
            BlendRagdollPose(f.from, f.to, f.Progress(now), shown);
            if (ApplyRagdollPose(ours, shown))
            {
                ++it;
                continue;
            }
            static int s_warned = 0;
            if (s_warned++ < 5)
                LOG_WARN("Bodies: couldn't put %s (%08X) into the other game's pose (skeletons differ?)", Name(ours),
                    it->first);
            it = m_follow.erase(it);
        }
    }

    void BodySync::Update(coop::Coop& coop, const Npcs& npcs, const coop::Pose& me, uint32_t now)
    {
        if (InLoadingScreen())
            return;
        std::vector<net::NpcPose> poses = coop.TakeNpcPoses();
        bool host = coop.GetRole() == coop::Role::Host;
        m_grabbed = GrabbedItem();
        m_posesHeard += static_cast<uint32_t>(poses.size());
        if (host)
        {
            m_follow.erase(m_grabbed);
            SendToArrivals(coop);
            HoldFriendPoses(me, now);
        }
        else
        {
            SendDragged(coop, npcs, now);
            LeadHere(coop, npcs, me, now);
        }
        for (net::NpcPose& p : poses)
        {
            // both drag it: the host's player keeps it
            if (!host && p.held && p.hosts && p.ref == m_dragged)
            {
                if (m_dragging)
                {
                    LOG_INFO("Bodies: the host's player drags %08X too; ours let go of it", p.ref);
                    LetGoOfGrab();
                    m_grabbed = 0;
                }
                m_dragged = 0;
                m_dragging = false;
            }
            if (!host && (p.ref == m_dragged || m_led.count(p.ref)))
                continue;
            if (host)
            {
                if (p.ref == m_grabbed)
                {
                    if (p.held)
                        m_sent.erase(p.ref);   // sent again, so that their game hears our player has it
                    continue;
                }
                TESObjectREFR* body = LookupRef(p.ref);
                coop::Pose at;
                if (!(body && GetPose(body, at) && PhysicsThere(me, at)))
                {
                    if (m_friendPoses.size() >= kMaxKept && !m_friendPoses.count(p.ref))
                        m_friendPoses.erase(std::min_element(m_friendPoses.begin(), m_friendPoses.end(),
                            [](const auto& x, const auto& y) { return x.second.gotAt - y.second.gotAt > 0x80000000u; }));
                    m_friendPoses[p.ref] = Left{p, nullptr, 0, now};
                }
            }
            if (m_follow.size() >= kMaxKept && !m_follow.count(p.ref))
                continue;
            Follow& f = m_follow[p.ref];
            if (f.to.quats.empty())
                f.from = p;
            else
            {
                BlendRagdollPose(f.from, f.to, f.Progress(now), f.from);
                f.span = (std::clamp)(now - f.at, 50u, 250u);
            }
            f.to = std::move(p);
            f.at = now;
            f.resting = f.unstable = false;
        }
        FollowPoses(npcs, host, now);
    }

    void BodySync::Forget()
    {
        *this = BodySync();
    }
}
