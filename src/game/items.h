// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/coop.h"

#include <cstdint>
#include <map>

class TESObjectREFR;

namespace game
{
#ifdef NVCOOP_LAB
    void LabOldItemIds(bool on);   // true: as before the fix, a load leaves the old IDs known
    bool LabOldItemIds();
#endif

    class WorldItems
    {
    public:
        void Update(coop::Coop& coop, uint32_t now);

        uint32_t MovesSent() const { return m_allSent; }
        uint32_t MovesApplied() const { return m_allMoved; }
        uint32_t Sank() const { return m_sank; }

        void Forget();

    private:
        void HostApply(coop::Coop& coop, uint32_t now);
        struct Glide
        {
            coop::ItemPose from, to;
            uint32_t startedAt = 0;
            bool held = false;
            uint32_t notBefore = 0;   // stays in place at least until then, while the floor under it loads
        };
        struct Settling
        {
            uint32_t since = 0;
            float z = 0;
        };
        void HoldInPlace(TESObjectREFR* ref, const coop::ItemPose& at, uint32_t now);
        void GlideTo(uint32_t ref, const coop::ItemPose& to, bool held, uint32_t now, const char* whose);
        void Glides(uint32_t now);
        bool Following(uint32_t ref, uint32_t now) const;
        std::map<uint32_t, Glide> m_glides;
        std::map<uint32_t, Settling> m_settling;
        uint32_t m_grabbed = 0;
        const void* m_floorArea = nullptr;   // the place our player is in, and until when its floors may still be loading
        uint32_t m_floorsUntil = 0;
        uint32_t m_sank = 0;   // items that ended up below where they were put

        uint32_t m_nextLook = 0;
        const void* m_area = nullptr;
        float m_lastX = 0, m_lastY = 0, m_lastZ = 0;   // our player at the last look
        uint32_t m_attackedAt = 0;
        bool m_attacked = false;
        double m_lookMs = 0;
        uint32_t m_looks = 0, m_near = 0, m_takes = 0, m_drops = 0, m_refunds = 0, m_made = 0, m_removed = 0,
            m_moved = 0, m_sent = 0, m_nextLog = 0;
        uint32_t m_allSent = 0, m_allMoved = 0;
    };
}
