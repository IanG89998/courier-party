// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace coop
{
    constexpr uint32_t kClockAskEveryMs = 10000;
    constexpr uint32_t kClockFirstAsksMs = 1000;
    constexpr int kClockFirstAsks = 5;

    // How far the host's clock is ahead of ours. Each answer gives one measure; the one whose trip was shortest is
    // the most exact (its error is at most half the trip), so that one of the last few counts.
    class SharedClock
    {
    public:
        // we asked at `sent` and got the answer at `got` (our clock); the host's clock said `host` in between
        bool Add(uint64_t sent, uint64_t host, uint64_t got)
        {
            if (got < sent || got - sent > 60000)
                return false;
            uint64_t middle = sent + (got - sent) / 2;
            m_samples[m_next] = {static_cast<int64_t>(host - middle), static_cast<uint32_t>(got - sent)};
            m_next = (m_next + 1) % kKept;
            m_count = m_count < kKept ? m_count + 1 : kKept;
            return true;
        }
        bool Known() const { return m_count > 0; }
        int64_t OffsetMs() const { return Best().offset; }
        uint32_t TripMs() const { return Best().trip; }

    private:
        static constexpr size_t kKept = 8;
        struct Sample { int64_t offset = 0; uint32_t trip = 0; };
        Sample Best() const
        {
            Sample best = m_samples[0];
            for (size_t i = 1; i < m_count; ++i)
                if (m_samples[i].trip < best.trip)
                    best = m_samples[i];
            return m_count ? best : Sample{};
        }
        std::array<Sample, kKept> m_samples{};
        size_t m_next = 0, m_count = 0;
    };
}
