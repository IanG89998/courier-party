// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Taken from Sufficingpit29's pull request #10 (https://github.com/Zyrcxies/NewVegasCoop/pull/10) and changed here.
// A dead body's pose: the host's game sends it while it changes, and once more, reliably, when it lies still. While a
// friend's player drags a body, and until it lies still after that, that friend's game sends it instead.

#pragma once

#include "coop/coop.h"

#include <cstdint>
#include <map>
#include <vector>

class TESObjectREFR;

namespace game
{
    class Npcs;

    class BodySync
    {
    public:
        void Share(coop::Coop& coop, TESObjectREFR* actor, uint32_t ref, const coop::Pose& at, const coop::Pose& me,
            uint32_t now);
        void Update(coop::Coop& coop, const Npcs& npcs, const coop::Pose& me, uint32_t now);
        void Forget();
        uint32_t PosesSent() const { return m_posesSent; }
        uint32_t PosesHeard() const { return m_posesHeard; }

    private:
        struct Sent
        {
            net::NpcPose pose;
            uint32_t changedAt = 0, nextAt = 0;
            bool settled = false;
            uint32_t space = 0;
        };
        struct Follow
        {
            net::NpcPose from, to;
            uint32_t at = 0, span = 100;
            bool shown = false;
            bool resting = false, unstable = false;
            float Progress(uint32_t now) const;
        };

        bool Send(coop::Coop& coop, TESObjectREFR* body, uint32_t ref, Sent& sent, uint32_t now,
            bool held);
        void SendDragged(coop::Coop& coop, const Npcs& npcs, uint32_t now);
        void LeadHere(coop::Coop& coop, const Npcs& npcs, const coop::Pose& me, uint32_t now);
        void SendToArrivals(coop::Coop& coop);
        void HoldFriendPoses(const coop::Pose& me, uint32_t now);
        void FollowPoses(const Npcs& npcs, bool host, uint32_t now);
        bool OthersMove(uint32_t ref, uint32_t now) const;

        std::map<uint32_t, Sent> m_sent;
        std::map<uint32_t, Sent> m_led;
        std::map<uint32_t, Follow> m_follow;
        struct Left { net::NpcPose pose; const void* model = nullptr; uint32_t heldAt = 0, gotAt = 0; };
        std::map<uint32_t, Left> m_friendPoses;
        std::map<uint8_t, uint32_t> m_friendSpaces;
        uint32_t m_dragged = 0, m_draggedUntil = 0;
        bool m_dragging = false;
        Sent m_dragSent;
        uint32_t m_nextLead = 0, m_nextHold = 0;
        uint32_t m_grabbed = 0;   // what our player drags or carries, by our ref
        uint32_t m_posesSent = 0, m_posesHeard = 0;
    };
}
