// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Rigid bodies: taken from Sufficingpit29's pull request #10 (https://github.com/Zyrcxies/NewVegasCoop/pull/10).

#include "game/havok.h"

#include "game/addresses.h"
#include "game/game.h"

#include "nvse/GameObjects.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace game
{
    char* NiNodeOf(char* object)
    {
        if (!object)
            return nullptr;
        void** vtbl = *reinterpret_cast<void***>(object);
        return vtbl ? reinterpret_cast<char*(__thiscall*)(char*)>(vtbl[3])(object) : nullptr;
    }

    void* RigidBodyOf(char* node)
    {
        // NiAVObject +0x1C: its collision object; +0x10 of that: its body. A bhkRigidBody is known by its NiRTTI
        // (0x012681C0; NiObject vtable slot 2 is GetRTTI, an NiRTTI is {name, parent})
        char* collision = *reinterpret_cast<char**>(node + 0x1C);
        char* body = collision ? *reinterpret_cast<char**>(collision + 0x10) : nullptr;
        if (!body)
            return nullptr;
        void** vtbl = *reinterpret_cast<void***>(body);
        const void* rtti = vtbl ? reinterpret_cast<const void*(__thiscall*)(void*)>(vtbl[2])(body) : nullptr;
        for (int i = 0; rtti && i < 16; ++i, rtti = reinterpret_cast<const void* const*>(rtti)[1])
            if (reinterpret_cast<uintptr_t>(rtti) == 0x012681C0)
                return body;
        return nullptr;
    }

    namespace
    {
        void RestUnder(char* object, int depth)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 32)
                return;
            if (void* body = RigidBodyOf(node))
            {
                static const float kZero[3] = {};
                reinterpret_cast<void(__thiscall*)(void*, const float*)>(0x005615D0)(body, kZero);   // linear
                reinterpret_cast<void(__thiscall*)(void*, const float*)>(0x00561630)(body, kZero);   // angular
            }
            char* const* children = *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren);
            uint16_t slots = *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (children[i])
                    RestUnder(children[i], depth + 1);
        }
    }

    namespace
    {
        const char* FindNamed(char* object, const char* name, int depth)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 64)
                return nullptr;
            const char* n = *reinterpret_cast<const char* const*>(node + 0x08);   // NiObjectNET: its name
            if (n && std::strcmp(n, name) == 0)
                return node;
            char* const* children = *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren);
            uint16_t slots = *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (const char* found = children[i] ? FindNamed(children[i], name, depth + 1) : nullptr)
                    return found;
            return nullptr;
        }
    }

    bool NodeWorldPos(TESObjectREFR* ref, const char* name, float (&xyz)[3])
    {
        const char* node = ref ? FindNamed(reinterpret_cast<char*>(ref->GetNiNode()), name, 0) : nullptr;
        if (node)
            std::memcpy(xyz, node + layout::kNodeWorldTranslate, sizeof(xyz));
        return node != nullptr;
    }

    namespace
    {
        void WeaponNodesUnder(char* object, const std::string& on, bool hidden, int depth, std::string& out)
        {
            char* node = NiNodeOf(object);
            if (!node || depth > 64 || out.size() > 2000)
                return;
            const char* n = *reinterpret_cast<const char* const*>(node + 0x08);
            std::string name = n ? n : "";
            hidden = hidden || (*reinterpret_cast<const uint32_t*>(node + 0x30) & 1);   // NiAVObject flags: not drawn
            char* const* children = *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren);
            uint16_t slots = *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots);
            int count = 0;
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                count += children[i] != nullptr;
            if (name.find("eapon") != std::string::npos)
            {
                const auto* at = reinterpret_cast<const float*>(node + layout::kNodeWorldTranslate);
                char one[256];
                std::snprintf(one, sizeof(one), "%s'%s' on '%s' hidden=%d children=%d pos=%.1f,%.1f,%.1f",
                    out.empty() ? "" : " ; ", name.c_str(), on.c_str(), hidden ? 1 : 0, count, at[0], at[1], at[2]);
                out += one;
            }
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                if (children[i])
                    WeaponNodesUnder(children[i], name, hidden, depth + 1, out);
        }
    }

    std::string WeaponNodes(TESObjectREFR* ref)
    {
        std::string out;
        if (ref)
            WeaponNodesUnder(reinterpret_cast<char*>(ref->GetNiNode()), "", false, 0, out);
        return out;
    }

    namespace
    {
        void CountShapes(char* object, bool hidden, int depth, int& drawn, int& off, float& faint)
        {
            if (!object || depth > 64)
                return;
            hidden = hidden || (*reinterpret_cast<const uint32_t*>(object + layout::kNiFlags) & 1);
            char* node = NiNodeOf(object);
            if (!node)
            {
                ++(hidden ? off : drawn);
                const char* shader = hidden ? nullptr : *reinterpret_cast<const char* const*>(object + 0xA8);
                if (shader && !IsBadReadPtr(shader + 0x2C, 4))   // not every leaf is a shape
                    faint = (std::min)(faint, *reinterpret_cast<const float*>(shader + 0x2C));   // how much of it shows
                return;
            }
            char* const* children = *reinterpret_cast<char* const* const*>(node + layout::kNiNodeChildren);
            uint16_t slots = *reinterpret_cast<const uint16_t*>(node + layout::kNiNodeChildSlots);
            for (uint16_t i = 0; children && slots <= 512 && i < slots; ++i)
                CountShapes(children[i], hidden, depth + 1, drawn, off, faint);
        }
    }

    std::string OwnBody()
    {
        TESObjectREFR* me = Player();
        char* root = me && me->renderState ? reinterpret_cast<char*>(me->renderState->niNode) : nullptr;
        const auto* pc = reinterpret_cast<const uint8_t*>(me);
        char text[512];
        if (!root)
            return "mybody none";
        int drawn = 0, off = 0, up = 0;
        float faint = 1;
        CountShapes(root, false, 0, drawn, off, faint);
        // the frame in which its fade node was last looked at to be drawn, and how much of it showed
        int unseen = *reinterpret_cast<const int*>(0x11F9138) - *reinterpret_cast<const int*>(root + 0xC8);
        float fade = *reinterpret_cast<const float*>(root + 0xB8);
        void* cell = me->parentCell;
        char* home = cell ? static_cast<char*>(reinterpret_cast<void*(__thiscall*)(void*)>(layout::kCellNode)(cell)) : nullptr;
        auto in = [&](char* n) {   // is it under the node of the cell we are in?
            for (; n && home && n != home; n = *reinterpret_cast<char**>(n + 0x18)) {}
            return n && home;
        };
        char* first = *reinterpret_cast<char* const*>(pc + 0x694);
        bool inCell = in(root), arms = in(first);   // and what first person shows
        std::string over;   // the nodes above it, with a * on each that isn't drawn
        for (char* n = *reinterpret_cast<char**>(root + 0x18); n && up < 16; n = *reinterpret_cast<char**>(n + 0x18), ++up)
        {
            const char* name = *reinterpret_cast<const char* const*>(n + 0x08);
            over += std::string(over.empty() ? "" : "/") + (name && *name ? name : "?") +
                (*reinterpret_cast<const uint32_t*>(n + layout::kNiFlags) & 1 ? "*" : "");
        }
        const float* at = reinterpret_cast<const float*>(root + layout::kNodeWorldTranslate);
        float pelvis[3] = {};
        NodeWorldPos(me, "Bip01 Pelvis", pelvis);
        std::snprintf(text, sizeof(text), "mybody third=%d%d%d flags=%X scale=%.2f drawn=%d off=%d at=%.0f,%.0f,%.0f "
            "root=%.0f,%.0f,%.0f pelvis=%.0f,%.0f,%.0f life=%d incell=%d arms=%d armsflags=%X unseen=%d fade=%.2f faint=%.2f over=", pc[0x64A], pc[0x64C], pc[0x64D],
            *reinterpret_cast<const uint32_t*>(root + layout::kNiFlags), *reinterpret_cast<const float*>(root + 0x64),
            drawn, off, me->posX, me->posY, me->posZ, at[0], at[1], at[2], pelvis[0], pelvis[1], pelvis[2],
            LifeState(me), inCell ? 1 : 0, arms ? 1 : 0, first ? *reinterpret_cast<const uint32_t*>(first + layout::kNiFlags) : 0, unseen, fade, faint);
        return text + over;
    }

    void RestBodies(TESObjectREFR* ref)
    {
        if (char* root = ref ? reinterpret_cast<char*>(ref->GetNiNode()) : nullptr)
            RestUnder(root, 0);
    }
}
