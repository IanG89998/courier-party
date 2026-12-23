// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

namespace game
{
    void FixCellWait();
    // Held while the main thread builds an outdoor cell of ours. False: the loading thread is building one now, so
    // try again later; waiting for it here could be for ever
    class NoCellLoads
    {
    public:
        NoCellLoads();
        ~NoCellLoads();
        NoCellLoads(const NoCellLoads&) = delete;
        NoCellLoads& operator=(const NoCellLoads&) = delete;
        explicit operator bool() const { return m_ok; }

    private:
        bool m_ok, m_held;
    };
#ifdef NVCOOP_LAB
    void LabCellWait(bool fixed);   // false: as the game does it
    std::string LabCellWaits();
    // guarded false: as before; meet: a load waits for one of ours to begin; stall: ours then waits for that load
    void LabCellLoads(bool guarded, bool meet, bool stall);
    std::string LabCellLoadsText();
#endif
}
