// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>

namespace coop
{
    enum class UseCommand
    {
        AsUsual,
        NotHere,
        OursAlone,
        TheirsAlone,   // not done here, sent to the friends
    };
    struct UseCommandFacts
    {
        bool replaying = false;
        bool onOurPlayer = false;
        bool screenOrControls = false;
        bool controls = false;
        bool opensScreen = false;
        bool ownUse = false;
        bool friendGame = false;
        bool friendsPlace = false;   // the script's object is where our game only runs because a friend is there
        bool kills = false;
    };
    inline UseCommand ForUse(const UseCommandFacts& f)
    {
        if (f.replaying)
            return f.onOurPlayer || f.screenOrControls || f.opensScreen ? UseCommand::NotHere : UseCommand::AsUsual;
        // the friend who is there sees and feels it: their game does the rest itself, but takes these from the host
        if (f.friendsPlace && f.screenOrControls)
            return UseCommand::TheirsAlone;
        if (f.friendsPlace && (f.opensScreen || (f.onOurPlayer && f.kills)))
            return UseCommand::NotHere;
        if (f.ownUse && f.screenOrControls && (!f.friendGame || f.controls))
            return UseCommand::OursAlone;
        return UseCommand::AsUsual;
    }

    inline UseCommand ForUseConversation(bool replaying, bool ownUse)
    {
        return replaying ? UseCommand::NotHere : ownUse ? UseCommand::OursAlone : UseCommand::AsUsual;
    }

    // An Activate in another player's line, or in a script that line sets off. The line's player "using" something runs
    // its script here (the world is the host's); what the use itself does (through a door, into a box) is theirs.
    enum class LineActivate
    {
        AsUsual,
        ScriptHere,
        InTheirGame,
    };
    struct LineActivateFacts
    {
        bool othersLine = false;
        bool byThem = false;
        bool runsScript = false;
        bool activator = false;
    };
    inline LineActivate ForLineActivate(const LineActivateFacts& f)
    {
        if (!f.othersLine || !f.byThem)
            return LineActivate::AsUsual;
        return f.runsScript ? LineActivate::ScriptHere : f.activator ? LineActivate::AsUsual : LineActivate::InTheirGame;
    }

    // A script starts a conversation with the player on a topic of its own: the topic to open it with. None for the
    // greeting, which an ordinary use of the NPC opens.
    constexpr uint32_t kGreetingTopic = 0x000000C8;
    inline uint32_t OwnTopic(uint32_t topic, bool isTopic) { return isTopic && topic != kGreetingTopic ? topic : 0; }

    constexpr uint16_t kBlockOnActivate = 2;
    inline bool ScriptHasBlock(const uint8_t* data, size_t size, uint16_t blockType)
    {
        if (!data)
            return false;
        auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | (data[at + 1] << 8)); };
        bool found = false;
        size_t at = 0;
        while (at + 4 <= size)
        {
            uint16_t op = u16(at);
            if (op == 0x1C)
            {
                at += 4;
                continue;
            }
            uint16_t length = u16(at + 2);
            if (op == 0x10 && length >= 2 && at + 6 <= size && u16(at + 4) == blockType)
                found = true;
            at += 4 + length;
        }
        return at == size && found;
    }

    enum class QuestCommandHere
    {
        AsUsual,
        NotHere,
        ToHost,
    };
    // A quest command in a friend's game, from any script but the mod's own or a dialogue line's (the host runs the
    // whole line): the host's game decides quests, so one of the host's quests is never changed here
    struct QuestCommandFacts
    {
        bool friendGame = false;
        bool oursOrLine = false;
        bool hostQuest = false;
        bool replaying = false;
        bool sentAsUse = false;
        bool hostNpcs = false;     // from a script on an NPC the host runs
        bool onActivate = false;   // in its OnActivate block
    };
    inline QuestCommandHere ForQuestCommand(const QuestCommandFacts& f)
    {
        if (!f.friendGame || f.oursOrLine || !f.hostQuest)
            return QuestCommandHere::AsUsual;
        // the host's own copy of that script decides, but our player's use of the NPC happens only here
        if (f.hostNpcs && !f.onActivate)
            return QuestCommandHere::NotHere;
        return f.replaying || f.sentAsUse ? QuestCommandHere::NotHere : QuestCommandHere::ToHost;
    }

    class RecentQuestCommands
    {
    public:
        static constexpr uint32_t kMs = 10000;
        static constexpr size_t kKept = 32;
        bool ShouldSend(uint8_t kind, uint32_t quest, uint32_t number, uint8_t on, uint32_t now)
        {
            for (Sent& s : m_sent)
                if (s.used && s.kind == kind && s.quest == quest && s.number == number && s.on == on)
                {
                    if (now - s.at < kMs)
                        return false;
                    s.at = now;
                    return true;
                }
            Sent& slot = m_sent[m_next];
            m_next = (m_next + 1) % kKept;
            slot = {true, kind, on, quest, number, now};
            return true;
        }
        void Clear() { *this = RecentQuestCommands{}; }

    private:
        struct Sent { bool used = false; uint8_t kind = 0, on = 0; uint32_t quest = 0, number = 0, at = 0; };
        Sent m_sent[kKept];
        size_t m_next = 0;
    };

    class QuestCommandGate
    {
    public:
        static constexpr uint32_t kPerSecond = 16;
        bool Take(uint8_t player, uint32_t now)
        {
            if (player >= kPlayers)
                return false;
            Slot& s = m_slots[player];
            if (now - s.since >= 1000)
            {
                s.since = now;
                s.count = 0;
            }
            return s.count++ < kPerSecond;
        }

    private:
        static constexpr uint8_t kPlayers = 9;
        struct Slot { uint32_t since = 0; uint32_t count = 0; };
        Slot m_slots[kPlayers];
    };

    inline bool ShareExplosion(bool host, bool byOurPlayer, bool objectsOwn)
    {
        return !objectsOwn && (host || byOurPlayer);
    }

    class OwnUseLock
    {
    public:
        static constexpr uint32_t kMs = 60000;
        enum class Step
        {
            None,
            Over,
            GiveBack,
        };
        void Locked(uint32_t now, uint8_t switches)
        {
            m_on = true;
            m_since = now;
            m_switches |= switches;
        }
        bool On() const { return m_on; }
        uint8_t Switches() const { return m_switches; }
        Step Update(uint32_t now, bool controlsLocked, bool inConversation)
        {
            if (!m_on)
                return Step::None;
            if (!controlsLocked)
            {
                Clear();
                return Step::Over;
            }
            if (inConversation)
                m_since = now;
            else if (now - m_since >= kMs)
                return Step::GiveBack;
            return Step::None;
        }
        bool ConversationClosed() const { return m_on; }
        void Clear()
        {
            m_on = false;
            m_switches = 0;
        }

    private:
        bool m_on = false;
        uint32_t m_since = 0;
        uint8_t m_switches = 0;
    };
}
