// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/bodyguards.h"
#include "net/protocol.h"

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace coop
{
    // A scene that changes the one "player" for good (a DLC's start, the final battle) and so has to take everyone.
    // Its reference's own script is held in every game until the host's game says all are there.
    enum class GateKind : uint8_t
    {
        Box,    // a trigger box. Its script runs in each game for its own player, so all have to stand in it
        Talk,   // someone's last line sets their script's bSaveGame: it saves, warns, and moves the player into the
                // final battle. The host's game runs it alone; the others follow the host
        Use,    // a door or activator whose script asks IsActionRef Player: the answer is no until then, and the host's
                // player uses it. The rest of its script goes on as always
        Quest,  // someone's last line starts a quest whose script moves the player: that script waits, in the host's game
        Enter,  // a trigger box that acts once, as someone steps in. The host's game runs it alone, as if its player had
                // just stepped in: it moves people of the story, and what it does to the player reaches the others too
        Walk,   // someone hired by <line> walks with "the player" and waits for the host. Asked for when a friend says
                // that line; nothing waits, and if the host doesn't come the hiring is undone
    };
    struct GateId
    {
        const char* file;
        uint32_t ref;          // the reference whose script does it, without the load order's byte
        const char* what;      // for "... takes everyone at once"
        GateKind kind = GateKind::Box;
        uint32_t quest = 0;    // Box, Enter, Use: it only does anything once this quest's stage <ready> is done and <over> isn't
        uint8_t ready = 0, over = 0;
        const char* var = nullptr;   // only while this variable of the quest, or its own, is <value>
        uint32_t script = 0;         // Quest: its script
        int16_t caps = 0;            // given by that last line, or paid (below 0); undone if it doesn't start
        uint8_t value = 1;
        // Quest: the story has moved on and the line can't be said again. Its script waits: they ask again by talking to
        // that person, and the host's game asks by itself when nobody does
        bool waits = false;
        uint32_t after = 0;    // Quest: also started once stage 100 of this quest is done: a friend's game can't start it
        uint32_t line = 0;     // Walk: the line that hires them
    };
    constexpr GateId kGates[] = {
        {"DeadMoney.esm", 0x00C59D, "Dead Money", GateKind::Box, 0x005229, 10, 100},   // the bunker's gas
        {"FalloutNV.esm", 0x121FF0, "the battle for Hoover Dam", GateKind::Talk},   // Caesar
        {"FalloutNV.esm", 0x11FC9E, "the battle for Hoover Dam", GateKind::Talk},   // Lucius
        {"FalloutNV.esm", 0x1264C5, "the battle for Hoover Dam", GateKind::Talk},   // Mr. House
        {"FalloutNV.esm", 0x16A21E, "the battle for Hoover Dam", GateKind::Talk},   // Yes Man
        {"FalloutNV.esm", 0x1206FE, "the battle for Hoover Dam", GateKind::Talk},   // Colonel Moore
        {"HonestHearts.esm", 0x009E7C, "the journey to Zion", GateKind::Quest, 0x011552, 0, 0, "bSlideShowStarted",
            0x01082B, 175, 0},                                                         // Jed Masterson
        {"OldWorldBlues.esm", 0x011D91, "Old World Blues", GateKind::Use, 0x002FCA, 0, 0, "bMoviePlaying"},   // the satellite
        {"DeadMoney.esm", 0x00D5AD, "the way back to the Mojave", GateKind::Use},      // the villa's gate
        {"HonestHearts.esm", 0x00A66E, "the way back to the Mojave", GateKind::Use},   // out of Zion
        {"LonesomeRoad.esm", 0x003300, "the way back to the Mojave", GateKind::Use},   // out of the Divide
        {"DeadMoney.esm", 0x013C86, "the talk at the fountain", GateKind::Use},        // Elijah
        {"DeadMoney.esm", 0x001314, "the way into the casino", GateKind::Use, 0x000FC1, 0, 100},   // no way back for long
        {"LonesomeRoad.esm", 0x00DEB3, "the missile launch", GateKind::Use, 0, 0, 0, "nState", 0, 0, 2},   // the lever
        {"LonesomeRoad.esm", 0x003D1B, "the end of Lonesome Road", GateKind::Use, 0x003615, 20, 30},   // out of the temple
        // Zion's two endings. Daniel's or Joshua's line moves the player each time, and an area on the way does too
        {"HonestHearts.esm", 0x0093C2, "the fight for Zion", GateKind::Quest, 0x00CC5A, 0, 0, "bRunTimer", 0x00CC57, 0, 1,
            true},
        {"HonestHearts.esm", 0x0093C2, "the way out through Pine Creek", GateKind::Quest, 0x00EE66, 0, 0, "bRunTimer",
            0x00EE65, 0, 1, true},
        {"HonestHearts.esm", 0x00F2C7, "the end at Three Marys", GateKind::Enter, 0x008A36, 0, 0, "iJoshuaSequence", 0, 0, 2},
        {"HonestHearts.esm", 0x0119BE, "the end at Three Marys", GateKind::Enter, 0x008A36, 0, 0, "iJoshuaSequence", 0, 0, 2},
        {"HonestHearts.esm", 0x00B4D4, "the meeting at Pine Creek", GateKind::Enter, 0x008A37, 10, 20},
        {"HonestHearts.esm", 0x0093C2, "the end at Pine Creek", GateKind::Quest, 0x010D96, 0, 0, "bStage2", 0x010D9A, 0, 0,
            true},
        {"HonestHearts.esm", 0x0093BE, "the end of Zion's story", GateKind::Quest, 0x010123, 0, 0, "bSlideShowStarted",
            0x010122, 0, 0, true, 0x008A37},   // Joshua, the way out, or the detonator (after)
        {"FalloutNV.esm", 0x115C60, "the walk with Orris", GateKind::Walk, 0, 0, 0, nullptr, 0, -kOrrisPrice, 1, false, 0,
            kOrrisHireLine},
    };
    constexpr uint8_t kGateCount = static_cast<uint8_t>(sizeof(kGates) / sizeof(kGates[0]));

    // One scene at a time, decided by the host's game. Everyone, the one at the gate too, keeps saying how they are.
    class BothGate
    {
    public:
        using Ready = net::GateReady;
        using Where = net::GateWhere;
        using Phase = net::GatePhase;
        using Why = net::GateWhy;
        static constexpr uint32_t kAnswerMs = 30000;     // for the question
        static constexpr uint32_t kBusyMs = 60000;       // for a talk, menu or scripted scene to end
        static constexpr uint32_t kBringMs = 90000;      // for a loading screen on the way
        static constexpr uint32_t kSilentMs = 5000;      // a game that says nothing is loading

        bool Start(uint8_t gate, uint8_t by, const std::vector<uint8_t>& players, uint32_t now)
        {
            if (IsOpen() || gate >= kGateCount)
                return false;
            m_gate = gate;
            m_by = m_who = by;
            m_why = Why::None;
            m_players.clear();
            for (uint8_t id : players)
                m_players[id].heardAt = now;
            m_players[by].heardAt = now;
            Enter(Phase::Waiting, now);
            return true;
        }

        void Status(uint8_t player, Ready ready, Where where, uint32_t now)
        {
            auto it = m_players.find(player);
            if (it == m_players.end())
                return;
            it->second.ready = ready;
            it->second.where = where;
            it->second.heard = true;
            it->second.heardAt = now;
        }

        void Answer(uint8_t player, bool yes)
        {
            auto it = m_players.find(player);
            if (m_phase != Phase::Asking || it == m_players.end() || player == m_by)
                return;
            if (yes)
                it->second.agreed = true;
            else
                End(Why::SaidNo, player);
        }

        void CallOff(uint8_t player)
        {
            if (player == m_by && (m_phase == Phase::Waiting || m_phase == Phase::Asking))
                End(Why::CalledOff, player);
        }

        void Left(uint8_t player)
        {
            if (!IsOpen())
                return;
            if (player == m_by)
                End(Why::Left, player);
            else
                m_players.erase(player);
        }

        // true: the phase changed, tell everyone
        bool Check(uint32_t now)
        {
            if (m_changed)
                return std::exchange(m_changed, false);
            if (!IsOpen())
                return false;
            bool heardAll = true, allThere = true, allAgreed = true;
            uint8_t busy = net::kNobody, late = net::kNobody;
            for (const auto& [id, p] : m_players)
            {
                bool silent = now - p.heardAt > kSilentMs;
                if (p.ready == Ready::Fighting)
                    return Stop(Why::Fighting, id);
                if (p.ready == Ready::Down)
                    return Stop(Why::Down, id);
                // on the way there a loading screen is expected
                if (m_phase != Phase::Bringing && (silent || p.ready == Ready::Loading))
                    return Stop(Why::Loading, id);
                if (p.ready == Ready::NoPlace)   // that place isn't in their game
                    return Stop(Why::NoPlace, id);
                // the one at the gate walks off: that calls it off too
                if (id == m_by && p.heard && !silent && p.ready != Ready::Loading && p.where != Where::There)
                    return Stop(Why::CalledOff, id);
                heardAll = heardAll && p.heard;
                if (p.where != Where::There || p.ready == Ready::Loading || silent)
                {
                    allThere = false;
                    late = id;
                }
                if (id != m_by && p.where == Where::Far && !p.agreed)   // those near are brought unasked
                {
                    allAgreed = false;
                    if (m_phase == Phase::Asking)
                        late = id;
                }
                if (id != m_by && p.ready == Ready::Busy)   // the one at the gate has our own box open
                    busy = id;
            }
            uint32_t in = now - m_since;
            switch (m_phase)
            {
            case Phase::Waiting:
                if (!heardAll)
                    return false;
                if (busy != net::kNobody)
                {
                    m_who = busy;
                    return in > kBusyMs && Stop(Why::WaitedTooLong, busy);
                }
                return Go(allAgreed ? Phase::Bringing : Phase::Asking, now);
            case Phase::Asking:   // a question is a menu too, so nobody counts as busy
                if (allAgreed)
                    return Go(Phase::Bringing, now);
                return in > kAnswerMs && Stop(Why::NoAnswer, late);
            case Phase::Bringing:
                if (allThere)
                    return Go(Phase::Started, now);
                return in > kBringMs && Stop(Why::NotThere, late);
            default:
                return false;
            }
        }

        bool IsOpen() const { return m_phase == Phase::Waiting || m_phase == Phase::Asking || m_phase == Phase::Bringing; }
        Phase Now() const { return m_phase; }
        Why Reason() const { return m_why; }
        uint8_t Gate() const { return m_gate; }
        uint8_t By() const { return m_by; }
        uint8_t Who() const { return m_who; }   // whom it waits for or who stopped it
        void Forget() { *this = BothGate(); }

    private:
        struct Person
        {
            Ready ready = Ready::Free;
            Where where = Where::Far;
            bool agreed = false, heard = false;
            uint32_t heardAt = 0;
        };

        void Enter(Phase phase, uint32_t now)
        {
            m_phase = phase;
            m_since = now;
        }
        bool Go(Phase phase, uint32_t now)
        {
            Enter(phase, now);
            return true;
        }
        void End(Why why, uint8_t who)
        {
            m_phase = Phase::Stopped;
            m_why = why;
            m_who = who;
            m_changed = true;
        }
        bool Stop(Why why, uint8_t who)
        {
            End(why, who);
            m_changed = false;
            return true;
        }

        Phase m_phase = Phase::Idle;
        Why m_why = Why::None;
        bool m_changed = false;
        uint8_t m_gate = 0, m_by = net::kNobody, m_who = net::kNobody;
        uint32_t m_since = 0;
        std::map<uint8_t, Person> m_players;
    };
}
