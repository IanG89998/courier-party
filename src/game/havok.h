// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Rigid bodies: taken from Sufficingpit29's pull request #10 (https://github.com/Zyrcxies/NewVegasCoop/pull/10).

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    char* NiNodeOf(char* object);     // the object as an NiNode, or null
    void* RigidBodyOf(char* node);    // the bhkRigidBody of a node's collision object, or null
    // where the node of that name is; false if there is none
    bool NodeWorldPos(TESObjectREFR* ref, const char* name, float (&xyz)[3]);
    std::string WeaponNodes(TESObjectREFR* ref);   // the lab: its nodes named after weapons, what they hang on, if drawn
    std::string OwnBody();   // our own third-person body: is it there, drawn, and in the cell we stand in
    void RestBodies(TESObjectREFR* ref);   // stops every rigid body of a reference where it is
}
