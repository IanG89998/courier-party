// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Taken from Sufficingpit29's pull request #10 (https://github.com/Zyrcxies/NewVegasCoop/pull/10) and changed here.

#pragma once

#include "net/protocol.h"

class TESObjectREFR;

namespace game
{
    const void* ModelOf(TESObjectREFR* ref);
    bool ReadRagdollPose(TESObjectREFR* actor, net::NpcPose& out);
    // puts the actor's bones and their rigid bodies there; rest: and lets them sleep
    bool ApplyRagdollPose(TESObjectREFR* actor, const net::NpcPose& pose, bool rest = false);
    void BlendRagdollPose(const net::NpcPose& a, const net::NpcPose& b, float t, net::NpcPose& out);
    float RagdollPoseChange(const net::NpcPose& a, const net::NpcPose& b);
}
