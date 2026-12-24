// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace game
{
    class Npcs;

    class Quests
    {
    public:
        void Update(coop::Coop& coop, uint32_t now);
        void SetNpcs(const Npcs& npcs) { m_npcs = &npcs; }
        void Stop();
        // a save is being loaded: its variables replace the ones here
        void Forget()
        {
            m_switched.clear();
            m_varsKnown = false;
            m_askVars = true;
            ForgetHosts();
        }
        // the host: variables of references a dialogue line's script set
        void ShareVars(coop::Coop& coop, std::vector<net::ScriptVar> changed);
#ifdef NVCOOP_LAB
        // A friend's copy of this quest stays as it is, whatever the host says (0: none), to see it reported
        void LabKeepOurs(uint32_t quest) { m_labKeep = quest; }
#endif

    private:
        void ForgetHosts()
        {
            m_hostQuests.clear();
            m_hostVars.clear();
            m_ourVars.clear();
        }
        void Host(coop::Coop& coop, uint32_t now);
        void Friend(coop::Coop& coop, uint32_t now);
        void SendVars(coop::Coop& coop);
        void EndSuitQuiet(uint32_t now);
        void AnswerVarAsks(coop::Coop& coop);
        void Progress(coop::Coop& coop, uint32_t now, bool host);
        bool m_notingProgress = false;
        std::map<std::pair<uint32_t, uint32_t>, uint64_t> m_vars;   // the quests' variables as last looked at
        // friends: what the host's game last said, to compare ours with
        void CheckDesyncs(coop::Coop& coop, uint32_t now);
        std::map<uint32_t, net::QuestState> m_hostQuests;
        std::map<std::pair<uint32_t, uint32_t>, uint64_t> m_hostVars, m_ourVars;
        std::map<std::pair<uint32_t, uint32_t>, bool> m_ownVars;   // looked up once: each player's own
        uint32_t m_nextCheck = 0;
        uint32_t m_labKeep = 0;
        bool m_varsKnown = false;
        std::set<uint32_t> m_varRefs;   // references whose variables a line changed this session
        bool m_askVars = true;
        const Npcs* m_npcs = nullptr;
        uint32_t m_varsSent = 0, m_varsSet = 0;
        std::vector<std::string> m_loadOrder;
        const std::vector<std::string>* m_questMods = nullptr;
        std::vector<std::pair<uint32_t, uint32_t>> m_prints;
        uint32_t m_joins = 0;
        size_t m_resendAt = 0;
        uint32_t m_nextLook = 0;
        void Enables(coop::Coop& coop, uint32_t now, bool host);
        std::map<uint32_t, bool> m_switched;
        uint32_t m_nextSwitchedResend = 0;
        uint32_t m_enablesSent = 0, m_enablesSet = 0;
        bool m_detachedAll = false;
        bool m_notedOwn = false;
        uint32_t m_quietUntil = 0;
        double m_lookMs = 0;
        uint32_t m_looks = 0, m_sent = 0, m_set = 0, m_nextLog = 0, m_nextImplantLook = 0;
        uint32_t m_nextSuitLook = 0, m_suitQuietSince = 0;
    };
}
