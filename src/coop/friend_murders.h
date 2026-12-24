// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>

namespace coop
{
    // Whose kills the host's game made as its own player's: the victim, and the friend's character. The game raises
    // the alarm of a murder later than the kill, once the body has come to rest in its last animation.
    class FriendMurders
    {
    public:
        static constexpr uint32_t kKeepMs = 60000;
        static constexpr size_t kMost = 64;

        void Note(uint32_t victim, uint32_t by, uint32_t now)
        {
            for (auto it = kills_.begin(); it != kills_.end();)
                it = now - it->second.at > kKeepMs ? kills_.erase(it) : ++it;
            if (victim && by && (kills_.size() < kMost || kills_.count(victim)))
                kills_[victim] = {by, now};
        }

        void Forget(uint32_t victim) { kills_.erase(victim); }

        // The friend's character that killed this one, once; 0 when no friend did, or too long ago.
        uint32_t Take(uint32_t victim, uint32_t now)
        {
            auto it = kills_.find(victim);
            if (it == kills_.end())
                return 0;
            const uint32_t by = now - it->second.at > kKeepMs ? 0 : it->second.by;
            kills_.erase(it);
            return by;
        }

    private:
        struct Kill { uint32_t by, at; };
        std::map<uint32_t, Kill> kills_;
    };
}
