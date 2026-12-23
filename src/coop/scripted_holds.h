// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <set>
#include <vector>

namespace coop
{
    // What the host's scripts hold on a friend's player right now: controls switched off, screen effects and a scripted
    // walk. The scripts that would end them run in the host's game only, so when the session ends we end them.
    class ScriptedHolds
    {
    public:
        using Kind = net::PlayerCommandKind;

        void Done(const net::PlayerCommand& c)
        {
            switch (c.kind)
            {
            case Kind::DisableControls: m_switches |= c.flags; break;
            case Kind::EnableControls: m_switches &= static_cast<uint8_t>(~c.flags); break;
            case Kind::AddImageSpaceModifier: m_effects.insert(c.form); break;
            case Kind::RemoveImageSpaceModifier: m_effects.erase(c.form); break;
            case Kind::AddPlayerPackage: m_package = true; break;
            case Kind::RemovePlayerPackage: m_package = false; break;
            default: break;
            }
        }
        bool Any() const { return m_switches || m_package || !m_effects.empty(); }
        // the commands that end them all; nothing is held afterwards
        std::vector<net::PlayerCommand> GiveBack()
        {
            std::vector<net::PlayerCommand> out;
            auto add = [&](Kind kind, uint32_t form, uint8_t flags) {
                net::PlayerCommand c;
                c.kind = kind;
                c.form = form;
                c.flags = flags;
                out.push_back(c);
            };
            if (m_package)
                add(Kind::RemovePlayerPackage, 0, 0);
            for (uint32_t effect : m_effects)
                add(Kind::RemoveImageSpaceModifier, effect, 0);
            if (m_switches)
                add(Kind::EnableControls, 0, m_switches);
            *this = ScriptedHolds();
            return out;
        }

    private:
        uint8_t m_switches = 0;
        std::set<uint32_t> m_effects;
        bool m_package = false;
    };
}
