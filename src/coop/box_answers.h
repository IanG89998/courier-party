// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace coop
{
    // A script shows a box and reads the button some frames later. In a friend's game only that game knows the answer,
    // so it tells the host, whose game runs the same script once as if that button had been pressed there. What the
    // script does to "the player" on the way is the friend's: their own game has done it.

    // Whether a compiled script asks for the button: a call in an expression is an X and the command's number
    inline bool ReadsButton(const uint8_t* data, size_t size, uint32_t command)
    {
        for (size_t at = 0; data && at + 3 <= size; ++at)
            if (data[at] == 'X' && data[at + 1] == (command & 0xFF) && data[at + 2] == (command >> 8 & 0xFF))
                return true;
        return false;
    }

    // A script's "begin": its number, the length of its arguments, then which block (0 GameMode, 1 MenuMode) at `at`
    inline constexpr uint16_t kBeginBlock = 0x10;
    inline bool RunsForAnswer(const uint8_t* data, size_t size, size_t at)
    {
        return data && at + 2 <= size && data[at] <= 1 && data[at + 1] == 0;
    }
    // How far the script goes on from `at` for the friend's answer: only over the "begin" itself if it is such a block,
    // else as far as the game has set it
    inline uint32_t LengthForAnswer(const uint8_t* data, size_t size, size_t at, uint32_t length)
    {
        return at >= 2 && RunsForAnswer(data, size, at) ? data[at - 2] | data[at - 1] << 8 : length;
    }

    struct FileForm
    {
        const char* file;
        uint32_t form;   // without the load order's byte
    };
    // Boxes whose answer stays with the player who gave it, beside those of the scenes that take everyone
    constexpr FileForm kOwnAnswers[] = {
        {"FalloutNV.esm", 0x11206A}, {"FalloutNV.esm", 0x14B261}, {"FalloutNV.esm", 0x15725D},   // the Lucky 38's lifts:
        // they tell the companions, who are with the host, to wait or go home
        {"FalloutNV.esm", 0x10DDBB},                                                             // Gomorrah's lift
        {"FalloutNV.esm", 0x1252CE}, {"FalloutNV.esm", 0x137622},                                // Caesar (coop/surgery.h)
        {"FalloutNV.esm", 0x1164A4},                                                             // who the player is
    };
    // Quests an answer starts that act on the player who gave it: the fade, the held controls, what the treatment takes
    constexpr FileForm kAnswerQuests[] = {
        {"FalloutNV.esm", 0x152E8A}, {"FalloutNV.esm", 0x152E8B}, {"FalloutNV.esm", 0x152E8C},   // Camp Forlorn Hope
        {"DeadMoney.esm", 0x00A4F6}, {"OldWorldBlues.esm", 0x0048FE}, {"LonesomeRoad.esm", 0x00CBD5},   // auto-docs
    };

    // What the script asked about its player, in order. An item can be counted again after some were taken.
    class AnswerFacts
    {
    public:
        AnswerFacts() = default;
        explicit AnswerFacts(std::vector<net::PlayerFact> facts) : m_facts(std::move(facts)) {}
        void Add(uint8_t what, uint32_t arg, double value)
        {
            if (m_facts.size() < net::kMaxPlayerFacts)
                m_facts.push_back({what, arg, value});
        }
        const std::vector<net::PlayerFact>& All() const { return m_facts; }
        // the next answer to that question, or the last one again; false: they weren't asked
        bool Next(uint8_t what, uint32_t arg, double& value)
        {
            size_t& from = m_next[{what, arg}];
            for (size_t i = from; i < m_facts.size(); ++i)
                if (m_facts[i].what == what && m_facts[i].arg == arg)
                {
                    from = i + 1;
                    m_last[{what, arg}] = value = m_facts[i].value;
                    return true;
                }
            auto last = m_last.find({what, arg});
            if (last == m_last.end())
                return false;
            value = last->second;
            return true;
        }

    private:
        std::vector<net::PlayerFact> m_facts;
        std::map<std::pair<uint8_t, uint32_t>, size_t> m_next;
        std::map<std::pair<uint8_t, uint32_t>, double> m_last;
    };

    // A friend's game: right after an answer the host's copy of that object's variables is a step behind. They wait, so
    // that they don't put the next box back to the one before.
    class LateVars
    {
    public:
        static constexpr uint32_t kMs = 1500;
        void Answered(uint32_t ref, uint32_t now) { m_answered[ref] = now; }
        bool Keep(const net::ScriptVar& v, uint32_t now)
        {
            auto it = m_answered.find(v.form);
            if (it == m_answered.end() || now - it->second >= kMs)
                return false;
            m_kept[{v.form, v.var}] = v.bits;
            return true;
        }
        std::vector<net::ScriptVar> Due(uint32_t now)
        {
            std::vector<net::ScriptVar> out;
            for (auto it = m_answered.begin(); it != m_answered.end();)
            {
                if (now - it->second < kMs)
                {
                    ++it;
                    continue;
                }
                auto from = m_kept.lower_bound({it->first, 0});
                while (from != m_kept.end() && from->first.first == it->first)
                {
                    out.push_back({from->first.first, from->first.second, from->second});
                    from = m_kept.erase(from);
                }
                it = m_answered.erase(it);
            }
            return out;
        }
        void Clear()
        {
            m_answered.clear();
            m_kept.clear();
        }

    private:
        std::map<uint32_t, uint32_t> m_answered;
        std::map<std::pair<uint32_t, uint32_t>, uint64_t> m_kept;
    };

    // The host's game: who answered an object's box last. Two answers at once would do the same thing twice.
    class AnswerTurns
    {
    public:
        static constexpr uint32_t kMs = 3000;
        bool Take(uint32_t ref, uint8_t player, uint32_t now)
        {
            auto [it, isNew] = m_last.try_emplace(ref, Turn{player, now});
            if (!isNew && it->second.player != player && now - it->second.at < kMs)
                return false;
            it->second = {player, now};
            return true;
        }
        void Clear() { m_last.clear(); }

    private:
        struct Turn { uint8_t player = 0; uint32_t at = 0; };
        std::map<uint32_t, Turn> m_last;
    };
}
