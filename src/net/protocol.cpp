// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "net/protocol.h"

#include "coop/party_perks.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace net
{

    void Writer::U16(uint16_t v)
    {
        U8(static_cast<uint8_t>(v));
        U8(static_cast<uint8_t>(v >> 8));
    }

    void Writer::U32(uint32_t v)
    {
        U16(static_cast<uint16_t>(v));
        U16(static_cast<uint16_t>(v >> 16));
    }

    void Writer::F32(float v)
    {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        U32(bits);
    }

    void Writer::String(std::string_view s, size_t maxLength)
    {
        if (s.size() > maxLength)
            s = s.substr(0, maxLength);
        U16(static_cast<uint16_t>(s.size()));
        m_data.insert(m_data.end(), s.begin(), s.end());
    }

    bool Reader::Raw(void* out, size_t n)
    {
        if (n > m_size - m_pos)
            return false;
        std::memcpy(out, m_data + m_pos, n);
        m_pos += n;
        return true;
    }

    bool Reader::Type(MsgType& out)
    {
        uint8_t v;
        if (!U8(v))
            return false;
        out = static_cast<MsgType>(v);
        return true;
    }

    bool Reader::U8(uint8_t& out) { return Raw(&out, 1); }

    bool Reader::U16(uint16_t& out)
    {
        uint8_t b[2];
        if (!Raw(b, 2))
            return false;
        out = static_cast<uint16_t>(b[0] | (b[1] << 8));
        return true;
    }

    bool Reader::U32(uint32_t& out)
    {
        uint16_t lo, hi;
        if (!U16(lo) || !U16(hi))
            return false;
        out = lo | (static_cast<uint32_t>(hi) << 16);
        return true;
    }

    bool Reader::Flag(bool& out)
    {
        uint8_t v;
        if (!U8(v) || v > 1)
            return false;
        out = v == 1;
        return true;
    }

    bool Reader::F32(float& out)
    {
        uint32_t bits;
        if (!U32(bits))
            return false;
        std::memcpy(&out, &bits, 4);
        return std::isfinite(out) && std::fabs(out) < 1e7f;
    }

    bool Reader::String(std::string& out, size_t maxLength)
    {
        uint16_t length;
        if (!U16(length) || length > maxLength || length > m_size - m_pos)
            return false;
        out.assign(reinterpret_cast<const char*>(m_data + m_pos), length);
        m_pos += length;
        for (unsigned char c : out)
            if (c < 0x20 || c == 0x7F)
                return false;
        return true;
    }

    Bytes Encode(const Hello& m)
    {
        Writer w(MsgType::Hello);
        w.U32(m.version);
        w.String(m.name, kMaxNameLength);
        w.U8((m.hasMods ? 1 : 0) | (m.checkOnly ? 2 : 0));
        if (m.hasMods)
            w.Block(m.mods.data(), m.mods.size());
        return w.Take();
    }

    Bytes Encode(const Welcome& m)
    {
        Writer w(MsgType::Welcome);
        w.U8(m.playerId);
        w.String(m.hostName, kMaxNameLength);
        size_t count = w.Count8(m.questMods.size(), kMaxQuestMods);
        for (size_t i = 0; i < count; ++i)
            w.String(m.questMods[i], kMaxModFileNameLength);
        w.U8(static_cast<uint8_t>(m.mode.mode));
        w.Flag(m.mode.friendlyFire);
        w.U32(static_cast<uint32_t>(m.hostXp));
        return w.Take();
    }

    Bytes Encode(const Reject& m)
    {
        Writer w(MsgType::Reject);
        w.String(m.reason, kMaxReasonLength);
        return w.Take();
    }

    Bytes Encode(const PlayerJoined& m)
    {
        Writer w(MsgType::PlayerJoined);
        w.U8(m.playerId);
        w.String(m.name, kMaxNameLength);
        return w.Take();
    }

    Bytes Encode(const PlayerLeft& m)
    {
        Writer w(MsgType::PlayerLeft);
        w.U8(m.playerId);
        return w.Take();
    }

    Bytes Encode(const PlayerState& m)
    {
        Writer w(MsgType::PlayerState);
        w.U8(m.playerId);
        w.U32(m.timeMs);
        w.U32(m.space);
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        w.F32(m.heading);
        w.U8(m.flags);
        w.U16(m.moves);
        w.F32(m.pitch);
        w.U16(m.runSpeed);
        return w.Take();
    }

    Bytes Encode(const PlayerGear& m)
    {
        Writer w(MsgType::PlayerGear);
        w.U8(m.playerId);
        size_t count = w.Count8(m.items.size(), kMaxGearItems);
        for (size_t i = 0; i < count; ++i)
            w.U32(m.items[i]);
        return w.Take();
    }

    Bytes Encode(const Hit& m)
    {
        Writer w(MsgType::Hit);
        w.U8(m.playerId);
        w.U32(m.targetRef);
        w.F32(m.damage);
        w.Flag(m.killed);
        return w.Take();
    }

    Bytes Encode(const PlayerHealth& m)
    {
        Writer w(MsgType::PlayerHealth);
        w.U8(m.playerId);
        w.F32(m.health);
        w.F32(m.maxHealth);
        return w.Take();
    }

    Bytes Encode(const Damage& m)
    {
        Writer w(MsgType::Damage);
        w.U8(m.playerId);
        w.F32(m.amount);
        return w.Take();
    }

    Bytes Encode(const Revive& m)
    {
        Writer w(MsgType::Revive);
        w.U8(m.playerId);
        return w.Take();
    }

    Bytes Encode(const GameOver& m)
    {
        Writer w(MsgType::GameOver);
        w.U8(static_cast<uint8_t>(m.reason));
        w.U8(m.playerId);
        return w.Take();
    }

    bool Decode(Reader& r, Hello& m)
    {
        uint8_t flags;
        if (!r.U32(m.version) || !r.String(m.name, kMaxNameLength) || m.name.empty() || !r.U8(flags) || flags > 3)
            return false;
        m.hasMods = (flags & 1) != 0;
        m.checkOnly = (flags & 2) != 0;
        if (m.hasMods && !r.Block(m.mods.data(), m.mods.size()))
            return false;
        return r.AtEnd();
    }

    bool Decode(Reader& r, Welcome& m)
    {
        uint8_t count;
        if (!r.U8(m.playerId) || !r.String(m.hostName, kMaxNameLength) || !r.U8(count) || count > kMaxQuestMods)
            return false;
        m.questMods.resize(count);
        for (std::string& mod : m.questMods)
            if (!r.String(mod, kMaxModFileNameLength) || !IsPlainModFileName(mod, ModKind::Plugin))
                return false;
        uint8_t mode = 0, friendlyFire = 0;
        if (!r.U8(mode) || mode > static_cast<uint8_t>(coop::GameMode::Balanced) || !r.U8(friendlyFire) ||
            friendlyFire > 1)
            return false;
        m.mode = coop::SaveMode{static_cast<coop::GameMode>(mode), friendlyFire == 1};
        uint32_t xp = 0;
        if (!r.U32(xp) || xp > static_cast<uint32_t>(kMaxXp))
            return false;
        m.hostXp = static_cast<int32_t>(xp);
        return r.AtEnd();
    }

    bool Decode(Reader& r, Reject& m)
    {
        return r.String(m.reason, kMaxReasonLength) && r.AtEnd();
    }

    bool Decode(Reader& r, PlayerJoined& m)
    {
        return r.U8(m.playerId) && r.String(m.name, kMaxNameLength) && !m.name.empty() && r.AtEnd();
    }

    bool Decode(Reader& r, PlayerLeft& m)
    {
        return r.U8(m.playerId) && r.AtEnd();
    }

    bool Decode(Reader& r, PlayerState& m)
    {
        if (!r.U8(m.playerId) || !r.U32(m.timeMs) || !r.U32(m.space) || !r.F32(m.x) || !r.F32(m.y) || !r.F32(m.z))
            return false;
        if (!r.F32(m.heading) || !r.U8(m.flags) || (m.flags & ~kKnownPlayerStateFlags) != 0 || !r.U16(m.moves) ||
            !r.F32(m.pitch) || std::fabs(m.pitch) > kMaxPitch || !r.U16(m.runSpeed) || !r.AtEnd())
            return false;
        return true;
    }

    bool Decode(Reader& r, PlayerGear& m)
    {
        uint8_t count;
        if (!r.U8(m.playerId) || !r.U8(count) || count > kMaxGearItems)
            return false;
        m.items.resize(count);
        for (uint32_t& id : m.items)
            if (!r.U32(id))
                return false;
        return r.AtEnd();
    }

    bool Decode(Reader& r, Hit& m)
    {
        return r.U8(m.playerId) && r.U32(m.targetRef) && r.F32(m.damage) && r.Flag(m.killed) && r.AtEnd();
    }

    bool Decode(Reader& r, PlayerHealth& m)
    {
        return r.U8(m.playerId) && r.F32(m.health) && r.F32(m.maxHealth) && r.AtEnd() &&
            m.health >= -kMaxHealth && m.health <= kMaxHealth && m.maxHealth > 0 && m.maxHealth <= kMaxHealth;
    }

    bool Decode(Reader& r, Damage& m)
    {
        return r.U8(m.playerId) && r.F32(m.amount) && r.AtEnd();
    }

    bool Decode(Reader& r, Revive& m)
    {
        return r.U8(m.playerId) && r.AtEnd();
    }

    bool Decode(Reader& r, GameOver& m)
    {
        uint8_t reason = 0;
        if (!r.U8(reason) || reason > static_cast<uint8_t>(GameOverReason::Killed))
            return false;
        m.reason = static_cast<GameOverReason>(reason);
        return r.U8(m.playerId) && r.AtEnd();
    }

    Bytes Encode(const Attack& m)
    {
        Writer w(MsgType::Attack);
        w.U8(m.playerId);
        w.U8(m.release ? 0 : m.shots);
        w.U8(m.release ? 1 : m.reload ? 2 : 0);
        return w.Take();
    }

    bool Decode(Reader& r, Attack& m)
    {
        uint8_t flags;
        if (!r.U8(m.playerId) || !r.U8(m.shots) || !r.U8(flags) || !r.AtEnd() || flags > 2)
            return false;
        m.release = flags == 1;
        m.reload = flags == 2;
        if (m.release)
            return m.shots == 0;
        return m.shots <= kMaxShots && (m.shots >= 1 || m.reload);
    }

    Bytes Encode(const Travel& m)
    {
        Writer w(MsgType::Travel);
        w.U8(m.playerId);
        w.U32(m.space);
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        w.F32(m.heading);
        return w.Take();
    }

    Bytes EncodeRegroup()
    {
        return Writer(MsgType::Regroup).Take();
    }

    bool Decode(Reader& r, Travel& m)
    {
        return r.U8(m.playerId) && r.U32(m.space) && r.F32(m.x) && r.F32(m.y) && r.F32(m.z) && r.F32(m.heading) &&
            r.AtEnd() && m.space != 0;
    }

    namespace
    {
        bool ReadAngles(Reader& r, float& x, float& y, float& z)
        {
            return r.F32(x) && r.F32(y) && r.F32(z) && std::fabs(x) <= kMaxItemAngle && std::fabs(y) <= kMaxItemAngle &&
                std::fabs(z) <= kMaxItemAngle;
        }
    }

    bool IsSharedRef(uint32_t ref)
    {
        constexpr uint32_t kPlayerRef = 0x14;
        return ref != 0 && ref != kPlayerRef;
    }

    bool IsMadeWhilePlaying(uint32_t id)
    {
        return (id >> 24) == 0xFF;
    }

    Bytes Encode(const NpcStates& m)
    {
        Writer w(MsgType::NpcStates);
        w.U32(m.timeMs);
        w.U32(m.space);
        size_t count = w.Count8(m.npcs.size(), kMaxNpcsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            const NpcState& n = m.npcs[i];
            w.U32(n.ref);
            w.F32(n.x);
            w.F32(n.y);
            w.F32(n.z);
            w.F32(n.heading);
            w.U8(n.flags);
            w.U16(n.moves);
            w.F32(n.health);
            w.F32(n.maxHealth);
            w.U32(n.idle);
            w.U32(n.weapon);
            w.U32(n.base);
            w.U32(n.rolled);
            if (n.flags & kNpcDead)
            {
                w.U16(n.limbs);
                w.U8(n.pile);
            }
        }
        return w.Take();
    }

    bool Decode(Reader& r, NpcStates& m)
    {
        uint8_t count;
        if (!r.U32(m.timeMs) || !r.U32(m.space) || m.space == 0 || !r.U8(count) || count > kMaxNpcsPerMessage)
            return false;
        m.npcs.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            NpcState& n = m.npcs[i];
            if (!r.U32(n.ref) || !IsSharedRef(n.ref) || !r.F32(n.x) || !r.F32(n.y) || !r.F32(n.z) ||
                !r.F32(n.heading) || !r.U8(n.flags) || (n.flags & ~kKnownNpcFlags) != 0 || !r.U16(n.moves) ||
                !r.F32(n.health) || n.health < -kMaxHealth || n.health > kMaxHealth || !r.F32(n.maxHealth) ||
                !(n.maxHealth > 0) || n.maxHealth > kMaxHealth || !r.U32(n.idle) || (n.idle >> 24) == 0xFF ||
                !r.U32(n.weapon) || IsMadeWhilePlaying(n.weapon) || !r.U32(n.base) || IsMadeWhilePlaying(n.base) ||
                (IsMadeWhilePlaying(n.ref) && n.base == 0) || !r.U32(n.rolled) || IsMadeWhilePlaying(n.rolled))
                return false;
            if ((n.flags & kNpcDead) && (!r.U16(n.limbs) || n.limbs >= 0x8000 || !r.U8(n.pile) || n.pile > kPileLast))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.npcs[j].ref == n.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const NpcAttacks& m)
    {
        Writer w(MsgType::NpcAttacks);
        size_t count = w.Count8(m.attacks.size(), kMaxNpcsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.attacks[i].ref);
            w.U8(m.attacks[i].shots);
            w.U8((m.attacks[i].reload ? 1 : 0) | (m.attacks[i].release ? 2 : 0));
        }
        return w.Take();
    }

    Bytes Encode(const NpcGear& m)
    {
        Writer w(MsgType::NpcGear);
        w.U32(m.ref);
        size_t count = w.Count8(m.items.size(), kMaxGearItems);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.items[i].item);
            w.U8(m.items[i].health);
        }
        return w.Take();
    }

    bool Decode(Reader& r, NpcGear& m)
    {
        uint8_t count;
        if (!r.U32(m.ref) || !IsSharedRef(m.ref) || !r.U8(count) || count > kMaxGearItems)
            return false;
        m.items.resize(count);
        for (WornItem& i : m.items)
            if (!r.U32(i.item) || i.item == 0 || IsMadeWhilePlaying(i.item) || !r.U8(i.health) ||
                (i.health > 100 && i.health != kNoCondition))
                return false;
        return r.AtEnd();
    }

    bool Decode(Reader& r, NpcAttacks& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxNpcsPerMessage)
            return false;
        m.attacks.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            NpcAttack& a = m.attacks[i];
            uint8_t flags;
            if (!r.U32(a.ref) || !IsSharedRef(a.ref) || !r.U8(a.shots) || a.shots > kMaxShots || !r.U8(flags) ||
                flags > 3 || (a.shots == 0 && flags == 0))
                return false;
            a.reload = (flags & 1) != 0;
            a.release = (flags & 2) != 0;
            for (size_t j = 0; j < i; ++j)
                if (m.attacks[j].ref == a.ref)
                    return false;
        }
        return r.AtEnd();
    }

    bool IsDoorRef(uint32_t ref)
    {
        return ref != 0 && !IsMadeWhilePlaying(ref);
    }

    namespace
    {
        void WriteDoor(Writer& w, const DoorState& d)
        {
            w.U32(d.ref);
            w.U8(d.flags);
            w.U8(d.lockLevel);
        }

        bool ReadDoor(Reader& r, DoorState& d)
        {
            return r.U32(d.ref) && IsDoorRef(d.ref) && r.U8(d.flags) && (d.flags & ~(kDoorOpen | kDoorLocked)) == 0 &&
                r.U8(d.lockLevel);
        }
    }

    Bytes Encode(const DoorStates& m)
    {
        Writer w(MsgType::DoorStates);
        size_t count = w.Count8(m.doors.size(), kMaxDoorsPerMessage);
        for (size_t i = 0; i < count; ++i)
            WriteDoor(w, m.doors[i]);
        return w.Take();
    }

    bool Decode(Reader& r, DoorStates& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxDoorsPerMessage)
            return false;
        m.doors.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            if (!ReadDoor(r, m.doors[i]))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.doors[j].ref == m.doors[i].ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes EncodeDoorUse(const DoorState& m)
    {
        Writer w(MsgType::DoorUse);
        WriteDoor(w, m);
        return w.Take();
    }

    bool DecodeDoorUse(Reader& r, DoorState& m)
    {
        return ReadDoor(r, m) && r.AtEnd();
    }

    Bytes Encode(const LockAction& m)
    {
        Writer w(MsgType::LockAction);
        w.U32(m.ref);
        w.U8(static_cast<uint8_t>(m.how));
        return w.Take();
    }

    bool Decode(Reader& r, LockAction& m)
    {
        uint8_t how;
        if (!r.U32(m.ref) || !IsDoorRef(m.ref) || !r.U8(how) || how < static_cast<uint8_t>(LockHow::Picked) ||
            how > static_cast<uint8_t>(LockHow::Key) || !r.AtEnd())
            return false;
        m.how = static_cast<LockHow>(how);
        return true;
    }

    Bytes Encode(const Pickpocket& m)
    {
        Writer w(MsgType::Pickpocket);
        w.U32(m.ref);
        w.Flag(m.caught);
        w.U32(m.planted);
        return w.Take();
    }

    bool Decode(Reader& r, Pickpocket& m)
    {
        uint8_t caught;
        if (!r.U32(m.ref) || !m.ref || !r.U8(caught) || caught > 1 || !r.U32(m.planted) ||
            (caught && m.planted) || !r.AtEnd())
            return false;
        m.caught = caught != 0;
        return true;
    }

    bool IsContainerRef(uint32_t ref)
    {
        return IsSharedRef(ref);
    }

    namespace
    {
        bool ReadItem(Reader& r, ItemCount& m, bool signedCount)
        {
            uint32_t count;
            if (!r.U32(m.item) || !IsSharedRef(m.item) || !r.U32(count) || !r.U8(m.health) ||
                (m.health > 100 && m.health != kNoCondition) || !r.U8(m.mods) || m.mods > 7)
                return false;
            m.count = static_cast<int32_t>(count);
            if (signedCount)
                return m.count != 0 && m.count >= -kMaxItemCount && m.count <= kMaxItemCount;
            return m.count >= 1 && m.count <= kMaxItemCount;
        }

        void WriteItem(Writer& w, const ItemCount& m)
        {
            w.U32(m.item);
            w.U32(static_cast<uint32_t>(m.count));
            w.U8(m.health);
            w.U8(m.mods);
        }
    }

    Bytes Encode(const NpcSpotAsk& m)
    {
        Writer w(MsgType::NpcSpotAsk);
        size_t count = w.Count8(m.held.size(), kMaxNpcSpotAsks);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.held[i].ref);
            w.U32(m.held[i].space);
            w.F32(m.held[i].x);
            w.F32(m.held[i].y);
        }
        return w.Take();
    }

    bool Decode(Reader& r, NpcSpotAsk& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxNpcSpotAsks)
            return false;
        m.held.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            HeldNpc& h = m.held[i];
            if (!r.U32(h.ref) || !IsSharedRef(h.ref) || IsMadeWhilePlaying(h.ref) || !r.U32(h.space) || !r.F32(h.x) ||
                !r.F32(h.y))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.held[j].ref == h.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const NpcSpots& m)
    {
        Writer w(MsgType::NpcSpots);
        w.Flag(m.friendsPlaceRun);
        size_t count = w.Count8(m.spots.size(), kMaxNpcSpotAsks);
        for (size_t i = 0; i < count; ++i)
        {
            const NpcSpot& s = m.spots[i];
            w.U32(s.ref);
            w.U8(s.state);
            w.Flag(s.known);
            if (!s.known)
                continue;
            w.U32(s.space);
            w.F32(s.x);
            w.F32(s.y);
            w.F32(s.z);
        }
        return w.Take();
    }

    bool Decode(Reader& r, NpcSpots& m)
    {
        uint8_t count;
        if (!r.Flag(m.friendsPlaceRun) || !r.U8(count) || count == 0 || count > kMaxNpcSpotAsks)
            return false;
        m.spots.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            NpcSpot& s = m.spots[i];
            if (!r.U32(s.ref) || !IsSharedRef(s.ref) || IsMadeWhilePlaying(s.ref) || !r.U8(s.state) ||
                (s.state & ~kKnownSpotState) != 0 || !r.Flag(s.known) ||
                ((s.known || (s.state & ~kSpotHereRun)) && !(s.state & kSpotExists)))
                return false;
            if (s.known && (!r.U32(s.space) || !r.F32(s.x) || !r.F32(s.y) || !r.F32(s.z)))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.spots[j].ref == s.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes EncodeContainerView(uint32_t ref)
    {
        Writer w(MsgType::ContainerView);
        w.U32(ref);
        return w.Take();
    }

    bool DecodeContainerView(Reader& r, uint32_t& ref)
    {
        return r.U32(ref) && (ref == 0 || IsContainerRef(ref)) && r.AtEnd();
    }

    Bytes Encode(const ContainerChange& m)
    {
        Writer w(MsgType::ContainerChange);
        w.U32(m.ref);
        w.U32(m.seq);
        WriteItem(w, m.change);
        return w.Take();
    }

    bool Decode(Reader& r, ContainerChange& m)
    {
        return r.U32(m.ref) && IsContainerRef(m.ref) && r.U32(m.seq) && ReadItem(r, m.change, true) && r.AtEnd();
    }

    Bytes Encode(const ContainerContents& m)
    {
        Writer w(MsgType::ContainerContents);
        w.U32(m.ref);
        w.U32(m.seen);
        size_t count = w.Count16(m.items.size(), kMaxItemKinds);
        for (size_t i = 0; i < count; ++i)
            WriteItem(w, m.items[i]);
        return w.Take();
    }

    bool Decode(Reader& r, ContainerContents& m)
    {
        uint16_t count;
        if (!r.U32(m.ref) || !IsContainerRef(m.ref) || !r.U32(m.seen) || !r.U16(count) || count > kMaxItemKinds)
            return false;
        m.items.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            if (!ReadItem(r, m.items[i], false))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.items[j].SameKind(m.items[i]))
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const NpcPose& m)
    {
        Writer w(MsgType::NpcPose);
        w.U32(m.ref);
        w.U32(m.bonesHash);
        w.U8((m.held ? 1 : 0) | (m.last ? 2 : 0) | (m.hosts ? 4 : 0));
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        w.F32(m.nodeX);
        w.F32(m.nodeY);
        w.F32(m.nodeZ);
        for (int16_t q : m.nodeQuat)
            w.U16(static_cast<uint16_t>(q));
        w.F32(m.rootX);
        w.F32(m.rootY);
        w.F32(m.rootZ);
        size_t bones = std::min(m.quats.size() / 4, kMaxPoseBones);
        w.U8(static_cast<uint8_t>(bones));
        for (size_t i = 0; i < bones; ++i)
            w.U32(i < m.names.size() ? m.names[i] : 0);
        for (size_t i = 0; i < bones * 4; ++i)
            w.U16(static_cast<uint16_t>(m.quats[i]));
        bool world = m.world.size() == bones * NpcPose::kWorldPerBone;
        w.U8(world ? 1 : 0);
        if (world)
            for (int16_t v : m.world)
                w.U16(static_cast<uint16_t>(v));
        return w.Take();
    }

    namespace
    {
        bool ReadQuat(Reader& r, int16_t (&q)[4])
        {
            for (int16_t& v : q)
            {
                uint16_t u = 0;
                if (!r.U16(u))
                    return false;
                v = static_cast<int16_t>(u);
            }
            return true;
        }
    }

    bool Decode(Reader& r, NpcPose& m)
    {
        uint8_t bones = 0, flags = 0;
        if (!r.U32(m.ref) || !IsSharedRef(m.ref) || !r.U32(m.bonesHash) || !r.U8(flags) || flags > 7 ||
            !r.F32(m.x) || !r.F32(m.y) || !r.F32(m.z) ||
            !std::isfinite(m.x) || !std::isfinite(m.y) || !std::isfinite(m.z) || !r.F32(m.nodeX) || !r.F32(m.nodeY) ||
            !r.F32(m.nodeZ) || !std::isfinite(m.nodeX) || !std::isfinite(m.nodeY) || !std::isfinite(m.nodeZ) ||
            !ReadQuat(r, m.nodeQuat) || !r.F32(m.rootX) || !r.F32(m.rootY) || !r.F32(m.rootZ) ||
            !std::isfinite(m.rootX) || !std::isfinite(m.rootY) || !std::isfinite(m.rootZ) || !r.U8(bones) ||
            bones > kMaxPoseBones)
            return false;
        m.held = (flags & 1) != 0;
        m.last = (flags & 2) != 0;
        m.hosts = (flags & 4) != 0;
        m.names.resize(bones);
        for (uint32_t& n : m.names)
            if (!r.U32(n))
                return false;
        m.quats.resize(static_cast<size_t>(bones) * 4);
        for (int16_t& q : m.quats)
        {
            uint16_t v = 0;
            if (!r.U16(v))
                return false;
            q = static_cast<int16_t>(v);
        }
        uint8_t world = 0;
        if (!r.U8(world) || world > 1)
            return false;
        m.world.resize(world ? static_cast<size_t>(bones) * NpcPose::kWorldPerBone : 0);
        for (int16_t& q : m.world)
        {
            uint16_t v = 0;
            if (!r.U16(v))
                return false;
            q = static_cast<int16_t>(v);
        }
        return r.AtEnd();
    }

    Bytes EncodeItemRefund(const ItemCount& m)
    {
        Writer w(MsgType::ItemRefund);
        WriteItem(w, m);
        return w.Take();
    }

    bool DecodeItemRefund(Reader& r, ItemCount& m)
    {
        return ReadItem(r, m, true) && r.AtEnd();
    }

    namespace
    {
        bool ReadStack(Reader& r, uint32_t& base, int32_t& count)
        {
            uint32_t n;
            if (!r.U32(base) || !IsSharedRef(base) || !r.U32(n))
                return false;
            count = static_cast<int32_t>(n);
            return count >= 1 && count <= kMaxItemCount;
        }

        void WriteStack(Writer& w, uint32_t base, int32_t count)
        {
            w.U32(base);
            w.U32(static_cast<uint32_t>(count));
        }

        bool ReadCondition(Reader& r, uint8_t& health, uint8_t& mods)
        {
            return r.U8(health) && (health <= 100 || health == kNoCondition) && r.U8(mods) && mods <= 7;
        }

        void WriteCondition(Writer& w, uint8_t health, uint8_t mods)
        {
            w.U8(health);
            w.U8(mods);
        }
    }

    Bytes Encode(const ItemStates& m)
    {
        Writer w(MsgType::ItemStates);
        size_t count = w.Count8(m.items.size(), kMaxItemsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            const ItemState& it = m.items[i];
            w.U32(it.ref);
            w.U32(it.space);
            WriteStack(w, it.base, it.count);
            w.U8((it.present ? 1 : 0) | (it.held ? 2 : 0) | (it.parent ? 4 : 0) | (it.parent && it.parentOn ? 8 : 0));
            if (it.parent)
                w.U32(it.parent);
            w.F32(it.x);
            w.F32(it.y);
            w.F32(it.z);
            w.F32(it.rx);
            w.F32(it.ry);
            w.F32(it.rz);
            WriteCondition(w, it.health, it.mods);
        }
        return w.Take();
    }

    bool Decode(Reader& r, ItemStates& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxItemsPerMessage)
            return false;
        m.items.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            ItemState& it = m.items[i];
            uint8_t flags;
            if (!r.U32(it.ref) || !IsSharedRef(it.ref) || !r.U32(it.space) || !ReadStack(r, it.base, it.count) ||
                !r.U8(flags) ||
                flags > 15 || ((flags & 8) && !(flags & 4)))
                return false;
            if ((flags & 4) && (!r.U32(it.parent) || !IsSharedRef(it.parent) || IsMadeWhilePlaying(it.parent)))
                return false;
            if (!r.F32(it.x) || !r.F32(it.y) || !r.F32(it.z) || !ReadAngles(r, it.rx, it.ry, it.rz) ||
                !ReadCondition(r, it.health, it.mods))
                return false;
            it.present = (flags & 1) != 0;
            it.held = (flags & 2) != 0;
            it.parentOn = (flags & 8) != 0;
            for (size_t j = 0; j < i; ++j)
                if (m.items[j].ref == it.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const ItemMoves& m)
    {
        Writer w(MsgType::ItemMoves);
        size_t count = w.Count8(m.moves.size(), kMaxItemMovesPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            const ItemMove& it = m.moves[i];
            w.U32(it.ref);
            w.Flag(it.held);
            w.F32(it.x);
            w.F32(it.y);
            w.F32(it.z);
            w.F32(it.rx);
            w.F32(it.ry);
            w.F32(it.rz);
        }
        return w.Take();
    }

    bool Decode(Reader& r, ItemMoves& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxItemMovesPerMessage)
            return false;
        m.moves.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            ItemMove& it = m.moves[i];
            if (!r.U32(it.ref) || !IsSharedRef(it.ref) || !r.Flag(it.held) || !r.F32(it.x) || !r.F32(it.y) ||
                !r.F32(it.z) || !ReadAngles(r, it.rx, it.ry, it.rz))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.moves[j].ref == it.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const ItemTake& m)
    {
        Writer w(MsgType::ItemTake);
        w.U32(m.ref);
        WriteStack(w, m.base, m.count);
        WriteCondition(w, m.health, m.mods);
        return w.Take();
    }

    bool Decode(Reader& r, ItemTake& m)
    {
        return r.U32(m.ref) && IsSharedRef(m.ref) && ReadStack(r, m.base, m.count) &&
            ReadCondition(r, m.health, m.mods) && r.AtEnd();
    }

    Bytes Encode(const ItemDrop& m)
    {
        Writer w(MsgType::ItemDrop);
        WriteStack(w, m.base, m.count);
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        WriteCondition(w, m.health, m.mods);
        w.U32(m.space);
        w.F32(m.rx);
        w.F32(m.ry);
        w.F32(m.rz);
        w.U32(m.seq);
        return w.Take();
    }

    bool Decode(Reader& r, ItemDrop& m)
    {
        return ReadStack(r, m.base, m.count) && r.F32(m.x) && r.F32(m.y) && r.F32(m.z) &&
            ReadCondition(r, m.health, m.mods) && r.U32(m.space) && ReadAngles(r, m.rx, m.ry, m.rz) &&
            r.U32(m.seq) && r.AtEnd();
    }

    Bytes Encode(const ItemDropped& m)
    {
        Writer w(MsgType::ItemDropped);
        w.U32(m.seq);
        w.U32(m.ref);
        return w.Take();
    }

    bool Decode(Reader& r, ItemDropped& m)
    {
        return r.U32(m.seq) && r.U32(m.ref) && (!m.ref || IsSharedRef(m.ref)) && r.AtEnd();
    }

    Bytes Encode(const QuestStates& m)
    {
        Writer w(MsgType::QuestStates);
        size_t count = w.Count8(m.quests.size(), kMaxQuestsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            const QuestState& q = m.quests[i];
            w.U32(q.quest);
            w.U8(q.flags);
            w.U8(q.stage);
            size_t stages = w.Count8(q.done.size(), kMaxQuestStages);
            for (size_t j = 0; j < stages; ++j)
                w.U8(q.done[j]);
            size_t objectives = w.Count8(q.objectives.size(), kMaxQuestObjectives);
            for (size_t j = 0; j < objectives; ++j)
            {
                w.U32(q.objectives[j].id);
                w.U8(q.objectives[j].status);
            }
        }
        return w.Take();
    }

    bool Decode(Reader& r, QuestStates& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxQuestsPerMessage)
            return false;
        m.quests.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            QuestState& q = m.quests[i];
            uint8_t stages, objectives;
            if (!r.U32(q.quest) || q.quest == 0 || !r.U8(q.flags) || !r.U8(q.stage) || !r.U8(stages))
                return false;
            q.done.resize(stages);
            for (uint8_t& st : q.done)
                if (!r.U8(st))
                    return false;
            if (!r.U8(objectives))
                return false;
            q.objectives.resize(objectives);
            for (QuestObjective& o : q.objectives)
                if (!r.U32(o.id) || !r.U8(o.status) || o.status > 3)
                    return false;
            for (size_t j = 0; j < i; ++j)
                if (m.quests[j].quest == q.quest)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const ScriptVars& m)
    {
        Writer w(MsgType::ScriptVars);
        size_t count = w.Count8(m.vars.size(), kMaxVarsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.vars[i].form);
            w.U32(m.vars[i].var);
            w.U32(static_cast<uint32_t>(m.vars[i].bits));
            w.U32(static_cast<uint32_t>(m.vars[i].bits >> 32));
        }
        return w.Take();
    }

    bool Decode(Reader& r, ScriptVars& m)
    {
        uint8_t count;
        if (!r.U8(count) || count > kMaxVarsPerMessage)
            return false;
        m.vars.resize(count);
        for (ScriptVar& v : m.vars)
        {
            uint32_t low, high;
            if (!r.U32(v.form) || !v.form || !r.U32(v.var) || !r.U32(low) || !r.U32(high))
                return false;
            v.bits = low | (static_cast<uint64_t>(high) << 32);
        }
        return r.AtEnd();
    }

    namespace
    {
        void WriteVars(Writer& w, const std::vector<ScriptVar>& vars)
        {
            size_t count = w.Count8(vars.size(), kMaxProgressVars);
            for (size_t i = 0; i < count; ++i)
            {
                w.U32(vars[i].form);
                w.U32(vars[i].var);
                w.U32(static_cast<uint32_t>(vars[i].bits));
                w.U32(static_cast<uint32_t>(vars[i].bits >> 32));
            }
        }

        bool ReadVars(Reader& r, std::vector<ScriptVar>& vars)
        {
            uint8_t count;
            if (!r.U8(count) || count > kMaxProgressVars)
                return false;
            vars.resize(count);
            for (ScriptVar& v : vars)
            {
                uint32_t low, high;
                if (!r.U32(v.form) || !v.form || !r.U32(v.var) || !r.U32(low) || !r.U32(high))
                    return false;
                v.bits = low | (static_cast<uint64_t>(high) << 32);
            }
            return true;
        }
    }

    Bytes Encode(const QuestProgress& m)
    {
        Writer w(MsgType::QuestProgress);
        w.U32(m.script);
        w.U32(m.ref);
        w.U8(m.gone ? 1 : 0);
        WriteVars(w, m.vars);
        WriteVars(w, m.was);
        WriteVars(w, m.own);
        return w.Take();
    }

    bool Decode(Reader& r, QuestProgress& m)
    {
        uint8_t gone;
        if (!r.U32(m.script) || !m.script || !r.U32(m.ref) || !r.U8(gone) || gone > 1 || !ReadVars(r, m.vars) ||
            m.vars.empty() || !ReadVars(r, m.was) || !ReadVars(r, m.own))
            return false;
        m.gone = gone != 0;
        return r.AtEnd();
    }

    Bytes Encode(const std::vector<RefEnable>& m)
    {
        Writer w(MsgType::RefEnables);
        size_t count = w.Count8(m.size(), kMaxEnablesPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m[i].ref);
            w.Flag(m[i].enabled);
        }
        return w.Take();
    }

    bool Decode(Reader& r, std::vector<RefEnable>& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxEnablesPerMessage)
            return false;
        m.resize(count);
        for (RefEnable& e : m)
        {
            if (!r.U32(e.ref) || !IsSharedRef(e.ref) || IsMadeWhilePlaying(e.ref) || !r.Flag(e.enabled))
                return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const std::vector<ObjectState>& m)
    {
        Writer w(MsgType::ObjectStates);
        size_t count = w.Count8(m.size(), kMaxObjectsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m[i].ref);
            w.U8(static_cast<uint8_t>((m[i].destroyed ? 1 : 0) | (m[i].init ? 2 : 0)));
            w.U16(m[i].group);
            w.U8(m[i].plays);
            w.F32(m[i].health);
        }
        return w.Take();
    }

    bool Decode(Reader& r, std::vector<ObjectState>& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxObjectsPerMessage)
            return false;
        m.resize(count);
        for (ObjectState& o : m)
        {
            uint8_t flags;
            if (!r.U32(o.ref) || !IsSharedRef(o.ref) || IsMadeWhilePlaying(o.ref) || !r.U8(flags) || flags > 3 ||
                !r.U16(o.group) || (o.group != kNoAnimGroup && o.group >= kAnimGroupCount) || !r.U8(o.plays) ||
                !r.F32(o.health) || !(o.health == kNoHealth || (o.health >= 0 && o.health <= kMaxObjectHealth)))
                return false;
            o.destroyed = (flags & 1) != 0;
            o.init = (flags & 2) != 0;
        }
        return r.AtEnd();
    }

    Bytes Encode(const std::vector<ObjectLow>& m)
    {
        Writer w(MsgType::ObjectLows);
        size_t count = w.Count8(m.size(), kMaxObjectLowsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m[i].ref);
            w.F32(m[i].health);
        }
        return w.Take();
    }

    bool Decode(Reader& r, std::vector<ObjectLow>& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxObjectLowsPerMessage)
            return false;
        m.resize(count);
        for (ObjectLow& l : m)
            if (!r.U32(l.ref) || !IsSharedRef(l.ref) || IsMadeWhilePlaying(l.ref) || !r.F32(l.health) ||
                !(l.health >= 0 && l.health <= kMaxObjectHealth))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const TerminalUse& m)
    {
        Writer w(MsgType::TerminalUse);
        w.U8(m.player);
        w.U32(m.ref);
        w.U32(m.terminal);
        w.U8(m.entry);
        return w.Take();
    }

    bool Decode(Reader& r, TerminalUse& m)
    {
        return r.U8(m.player) && m.player <= kMaxPlayerId && r.U32(m.ref) && IsSharedRef(m.ref) &&
            !IsMadeWhilePlaying(m.ref) && r.U32(m.terminal) && m.terminal != 0 && !IsMadeWhilePlaying(m.terminal) &&
            r.U8(m.entry) && m.entry < kMaxTerminalEntries && r.AtEnd();
    }

    Bytes Encode(const ActivatorUse& m)
    {
        Writer w(MsgType::ActivatorUse);
        w.U8(m.player);
        w.U32(m.ref);
        return w.Take();
    }

    bool Decode(Reader& r, ActivatorUse& m)
    {
        return r.U8(m.player) && m.player <= kMaxPlayerId && r.U32(m.ref) && IsSharedRef(m.ref) &&
            !IsMadeWhilePlaying(m.ref) && r.AtEnd();
    }

    Bytes Encode(const AreaStep& m)
    {
        Writer w(MsgType::AreaStep);
        w.U32(m.ref);
        w.U32(m.script);
        w.Flag(m.in);
        return w.Take();
    }

    bool Decode(Reader& r, AreaStep& m)
    {
        return r.U32(m.ref) && IsSharedRef(m.ref) && !IsMadeWhilePlaying(m.ref) && r.U32(m.script) && m.script != 0 &&
            !IsMadeWhilePlaying(m.script) && r.Flag(m.in) && r.AtEnd();
    }

    namespace
    {
        void WriteCommand(Writer& w, const QuestCommand& m)
        {
            w.U8(static_cast<uint8_t>(m.kind));
            w.U32(m.quest);
            w.U32(m.number);
            w.U8(m.on);
            w.U32(m.script);
            w.U32(m.source);
            w.U8(m.onActivate);
        }

        bool ReadCommand(Reader& r, QuestCommand& m)
        {
            uint8_t kind;
            if (!r.U8(kind) || kind > static_cast<uint8_t>(QuestCommandKind::CompleteQuest) || !r.U32(m.quest) ||
                m.quest == 0 || IsMadeWhilePlaying(m.quest) || !r.U32(m.number) || !r.U8(m.on) || m.on > 1 ||
                !r.U32(m.script) || IsMadeWhilePlaying(m.script) || !r.U32(m.source) || !r.U8(m.onActivate) ||
                m.onActivate > 1)
                return false;
            m.kind = static_cast<QuestCommandKind>(kind);
            switch (m.kind)
            {
            case QuestCommandKind::SetStage:
                return m.number <= 255 && m.on == 0;
            case QuestCommandKind::ShowObjective:
            case QuestCommandKind::CompleteObjective:
                return m.number <= kMaxObjectiveIndex;
            case QuestCommandKind::CompleteQuest:
                return m.number == 0 && m.on == 0;
            }
            return false;
        }

        void WriteBits(Writer& w, uint64_t bits)
        {
            w.U32(static_cast<uint32_t>(bits));
            w.U32(static_cast<uint32_t>(bits >> 32));
        }

        bool ReadBits(Reader& r, uint64_t& bits)
        {
            uint32_t low, high;
            if (!r.U32(low) || !r.U32(high))
                return false;
            bits = low | (static_cast<uint64_t>(high) << 32);
            return true;
        }
    }

    Bytes Encode(const QuestCommand& m)
    {
        Writer w(MsgType::QuestCommand);
        WriteCommand(w, m);
        return w.Take();
    }

    bool Decode(Reader& r, QuestCommand& m) { return ReadCommand(r, m) && r.AtEnd(); }

    Bytes Encode(const BoxAnswer& m)
    {
        Writer w(MsgType::BoxAnswer);
        w.U32(m.ref);
        w.U32(m.script);
        w.U8(m.button);
        size_t count = w.Count8(m.own.size(), kMaxAnswerVars);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.own[i].var);
            WriteBits(w, m.own[i].bits);
        }
        count = w.Count8(m.facts.size(), kMaxPlayerFacts);
        for (size_t i = 0; i < count; ++i)
        {
            w.U8(m.facts[i].what);
            w.U32(m.facts[i].arg);
            uint64_t bits;
            std::memcpy(&bits, &m.facts[i].value, sizeof(bits));
            WriteBits(w, bits);
        }
        count = w.Count8(m.commands.size(), kMaxAnswerCommands);
        for (size_t i = 0; i < count; ++i)
            WriteCommand(w, m.commands[i]);
        return w.Take();
    }

    bool Decode(Reader& r, BoxAnswer& m)
    {
        uint8_t count;
        if (!r.U32(m.ref) || !IsSharedRef(m.ref) || IsMadeWhilePlaying(m.ref) || !r.U32(m.script) || !m.script ||
            IsMadeWhilePlaying(m.script) || !r.U8(m.button) || m.button > kMaxBoxButton || !r.U8(count) ||
            count > kMaxAnswerVars)
            return false;
        m.own.resize(count);
        for (ScriptVar& v : m.own)
        {
            v.form = m.ref;
            if (!r.U32(v.var) || !v.var || !ReadBits(r, v.bits))
                return false;
        }
        if (!r.U8(count) || count > kMaxPlayerFacts)
            return false;
        m.facts.resize(count);
        for (PlayerFact& f : m.facts)
        {
            uint64_t bits;
            if (!r.U8(f.what) || f.what >= kPlayerQuestions || !r.U32(f.arg) || !ReadBits(r, bits))
                return false;
            std::memcpy(&f.value, &bits, sizeof(bits));
            if (!std::isfinite(f.value))
                return false;
        }
        if (!r.U8(count) || count > kMaxAnswerCommands)
            return false;
        m.commands.resize(count);
        for (QuestCommand& c : m.commands)
            if (!ReadCommand(r, c))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const Progress& m)
    {
        Writer w(MsgType::Progress);
        w.U8(m.playerId);
        w.U32(static_cast<uint32_t>(m.xp));
        w.U32(static_cast<uint32_t>(m.karma));
        return w.Take();
    }

    bool Decode(Reader& r, Progress& m)
    {
        uint32_t xp, karma;
        if (!r.U8(m.playerId) || !r.U32(xp) || !r.U32(karma))
            return false;
        m.xp = static_cast<int32_t>(xp);
        m.karma = static_cast<int32_t>(karma);
        return m.xp >= 0 && m.xp <= kMaxXpGain && m.karma >= -kMaxKarmaChange && m.karma <= kMaxKarmaChange &&
            (m.xp || m.karma) && r.AtEnd();
    }

    Bytes Encode(const PartyProgress& m)
    {
        Writer w(MsgType::PartyProgress);
        w.U32(static_cast<uint32_t>(m.xp));
        w.U32(static_cast<uint32_t>(m.karma));
        w.U32(static_cast<uint32_t>(m.peopleKilled));
        w.U32(static_cast<uint32_t>(m.creaturesKilled));
        return w.Take();
    }

    bool Decode(Reader& r, PartyProgress& m)
    {
        uint32_t xp, karma, people, creatures;
        if (!r.U32(xp) || !r.U32(karma) || !r.U32(people) || !r.U32(creatures))
            return false;
        m.xp = static_cast<int32_t>(xp);
        m.karma = static_cast<int32_t>(karma);
        m.peopleKilled = static_cast<int32_t>(people);
        m.creaturesKilled = static_cast<int32_t>(creatures);
        return m.xp >= 0 && m.xp <= kMaxXp && m.karma >= -kMaxKarmaChange && m.karma <= kMaxKarmaChange &&
            m.peopleKilled >= 0 && m.peopleKilled <= kMaxKills && m.creaturesKilled >= 0 &&
            m.creaturesKilled <= kMaxKills && r.AtEnd();
    }

    Bytes Encode(const std::vector<Reputation>& m)
    {
        Writer w(MsgType::Reputations);
        size_t count = w.Count8(m.size(), kMaxReputationsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m[i].form);
            w.F32(m[i].fame);
            w.F32(m[i].infamy);
        }
        return w.Take();
    }

    bool Decode(Reader& r, std::vector<Reputation>& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxReputationsPerMessage)
            return false;
        m.resize(count);
        for (Reputation& rep : m)
            if (!r.U32(rep.form) || !IsSharedRef(rep.form) || IsMadeWhilePlaying(rep.form) || !r.F32(rep.fame) ||
                !r.F32(rep.infamy) || rep.fame < 0 || rep.fame > kMaxReputation || rep.infamy < 0 ||
                rep.infamy > kMaxReputation)
                return false;
        return r.AtEnd();
    }

    bool IsAnimPath(const std::string& path)
    {
        if (path.empty() || path.size() > kMaxAnimPath || path.find("..") != std::string::npos)
            return false;
        std::string lower;
        for (char c : path)
        {
            if (c == 0 || (!std::isalnum(static_cast<unsigned char>(c)) && !std::strchr(" _-.()\\", c)))
                return false;
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        auto starts = [&](const char* prefix) { return lower.compare(0, std::strlen(prefix), prefix) == 0; };
        bool under = starts("characters\\") || starts("meshes\\characters\\") || starts("animgroupoverride\\") ||
            starts("meshes\\animgroupoverride\\");
        return under && lower.size() > 3 && lower.compare(lower.size() - 3, 3, ".kf") == 0;
    }

    Bytes Encode(const PlayerModAnims& m)
    {
        Writer w(MsgType::PlayerModAnims);
        w.U8(m.player);
        size_t count = w.Count8(m.paths.size(), kMaxModAnims);
        for (size_t i = 0; i < count; ++i)
            w.String(m.paths[i], kMaxAnimPath);
        return w.Take();
    }

    bool Decode(Reader& r, PlayerModAnims& m)
    {
        uint8_t count;
        if (!r.U8(m.player) || !r.U8(count) || count > kMaxModAnims)
            return false;
        m.paths.resize(count);
        for (std::string& path : m.paths)
            if (!r.String(path, kMaxAnimPath) || !IsAnimPath(path))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const PlayerAnim& m)
    {
        Writer w(MsgType::PlayerAnim);
        w.U8(m.player);
        w.String(m.path, kMaxAnimPath);
        return w.Take();
    }

    bool Decode(Reader& r, PlayerAnim& m)
    {
        return r.U8(m.player) && r.String(m.path, kMaxAnimPath) && (m.path.empty() || IsAnimPath(m.path)) &&
            r.AtEnd();
    }

    Bytes Encode(const PartyPerks& m)
    {
        Writer w(MsgType::PartyPerks);
        w.U8(m.player);
        w.U8(m.perks);
        return w.Take();
    }

    bool Decode(Reader& r, PartyPerks& m)
    {
        return r.U8(m.player) && r.U8(m.perks) && (m.perks & ~coop::kPartyPerksAll) == 0 && r.AtEnd();
    }

    Bytes Encode(const Teleport& m)
    {
        Writer w(MsgType::Teleport);
        w.U8(m.mover);
        w.U8(m.target);
        return w.Take();
    }

    bool Decode(Reader& r, Teleport& m)
    {
        return r.U8(m.mover) && r.U8(m.target) && m.mover != m.target && r.AtEnd();
    }

    Bytes Encode(const Drag& m)
    {
        Writer w(MsgType::Drag);
        w.U8(m.dragger);
        w.U8(m.target);
        w.Flag(m.on);
        return w.Take();
    }

    bool Decode(Reader& r, Drag& m)
    {
        if (!r.U8(m.dragger) || !r.U8(m.target) || !r.Flag(m.on) || m.dragger == m.target || !r.AtEnd())
            return false;
        return true;
    }

    Bytes Encode(const HealAlly& m)
    {
        Writer w(MsgType::HealAlly);
        w.U8(m.giver);
        w.U8(m.target);
        w.U32(m.item);
        w.U8(m.medicine);
        w.Flag(m.fastMetabolism);
        w.U16(m.seq);
        return w.Take();
    }

    bool Decode(Reader& r, HealAlly& m)
    {
        if (!r.U8(m.giver) || !r.U8(m.target) || !r.U32(m.item) || !r.U8(m.medicine) || !r.Flag(m.fastMetabolism) ||
            !r.U16(m.seq) || !r.AtEnd() || m.giver == m.target || m.medicine > kMaxSkill)
            return false;
        return true;
    }

    Bytes Encode(const HealRefused& m)
    {
        Writer w(MsgType::HealRefused);
        w.U16(m.seq);
        w.U32(m.item);
        return w.Take();
    }

    bool Decode(Reader& r, HealRefused& m)
    {
        return r.U16(m.seq) && r.U32(m.item) && r.AtEnd();
    }

    Bytes Encode(const ModeChange& m)
    {
        Writer w(MsgType::Mode);
        w.U8(static_cast<uint8_t>(m.mode.mode));
        w.Flag(m.mode.friendlyFire);
        return w.Take();
    }

    bool Decode(Reader& r, ModeChange& m)
    {
        uint8_t mode = 0, friendlyFire = 0;
        if (!r.U8(mode) || mode < static_cast<uint8_t>(coop::GameMode::Normal) ||
            mode > static_cast<uint8_t>(coop::GameMode::Balanced) || !r.U8(friendlyFire) || friendlyFire > 1 ||
            !r.AtEnd())
            return false;
        m.mode = coop::SaveMode{static_cast<coop::GameMode>(mode), friendlyFire == 1};
        return true;
    }

    Bytes Encode(const SplitZonesOn& m)
    {
        Writer w(MsgType::SplitZones);
        w.Flag(m.on);
        return w.Take();
    }

    bool Decode(Reader& r, SplitZonesOn& m)
    {
        if (!r.Flag(m.on) || !r.AtEnd())
            return false;
        return true;
    }

    Bytes EncodeTravelMarkers(const std::vector<uint32_t>& refs)
    {
        Writer w(MsgType::TravelMarkers);
        size_t count = w.Count8(refs.size(), kMaxMarkersPerMessage);
        for (size_t i = 0; i < count; ++i)
            w.U32(refs[i]);
        return w.Take();
    }

    bool DecodeTravelMarkers(Reader& r, std::vector<uint32_t>& refs)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxMarkersPerMessage)
            return false;
        refs.resize(count);
        for (uint32_t& ref : refs)
            if (!r.U32(ref) || !IsSharedRef(ref) || IsMadeWhilePlaying(ref))
                return false;
        return r.AtEnd();
    }

    Bytes EncodeGains(const std::vector<ReputationGain>& m)
    {
        Writer w(MsgType::ReputationGain);
        size_t count = w.Count8(m.size(), kMaxReputationsPerMessage);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m[i].form);
            w.F32(m[i].fame);
            w.F32(m[i].infamy);
        }
        return w.Take();
    }

    bool DecodeGains(Reader& r, std::vector<ReputationGain>& m)
    {
        uint8_t count;
        if (!r.U8(count) || count == 0 || count > kMaxReputationsPerMessage)
            return false;
        m.resize(count);
        for (ReputationGain& g : m)
            if (!r.U32(g.form) || !IsSharedRef(g.form) || IsMadeWhilePlaying(g.form) || !r.F32(g.fame) ||
                !r.F32(g.infamy) || !(g.fame >= -kMaxReputation && g.fame <= kMaxReputation) ||
                !(g.infamy >= -kMaxReputation && g.infamy <= kMaxReputation) || (g.fame == 0 && g.infamy == 0))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const TalkState& m)
    {
        Writer w(MsgType::TalkState);
        w.U8(m.playerId);
        w.Flag(m.talking);
        w.U32(m.talking ? m.npc : 0);
        return w.Take();
    }

    bool Decode(Reader& r, TalkState& m)
    {
        if (!r.U8(m.playerId) || !r.Flag(m.talking) || !r.U32(m.npc))
            return false;
        return (m.npc == 0 || (m.talking && IsSharedRef(m.npc))) && r.AtEnd();
    }

    namespace
    {
        void WriteHeld(Writer& w, const std::vector<HeldItem>& held, size_t max)
        {
            size_t count = w.Count8(held.size(), max);
            for (size_t i = 0; i < count; ++i)
            {
                w.U32(held[i].form);
                w.U32(static_cast<uint32_t>(held[i].count));
            }
        }

        bool ReadHeld(Reader& r, std::vector<HeldItem>& held, size_t max)
        {
            uint8_t count;
            if (!r.U8(count) || count > max)
                return false;
            held.resize(count);
            for (HeldItem& h : held)
            {
                uint32_t n;
                if (!r.U32(h.form) || !h.form || IsMadeWhilePlaying(h.form) || !r.U32(n) ||
                    n > static_cast<uint32_t>(kMaxHeldCount))
                    return false;
                h.count = static_cast<int32_t>(n);
            }
            return true;
        }
    }

    Bytes Encode(const LineAnswer& m)
    {
        Writer w(MsgType::LineAnswer);
        w.U16(m.seq);
        return w.Take();
    }

    bool Decode(Reader& r, LineAnswer& m)
    {
        return r.U16(m.seq) && m.seq != 0 && r.AtEnd();
    }

    Bytes Encode(const PartyItems& m)
    {
        Writer w(MsgType::PartyItems);
        w.U8(m.player);
        WriteHeld(w, m.items, kMaxPartyItems);
        size_t notes = w.Count16(m.notes.size(), kMaxPartyNotes);
        for (size_t i = 0; i < notes; ++i)
            w.U32(m.notes[i]);
        return w.Take();
    }

    bool Decode(Reader& r, PartyItems& m)
    {
        uint16_t notes;
        if (!r.U8(m.player) || !ReadHeld(r, m.items, kMaxPartyItems) || !r.U16(notes) || notes > kMaxPartyNotes)
            return false;
        m.notes.resize(notes);
        for (uint32_t& note : m.notes)
            if (!r.U32(note) || !note || IsMadeWhilePlaying(note))
                return false;
        return r.AtEnd();
    }

    namespace
    {
        void Put(Writer& w, const GateSpot& s)
        {
            w.U32(s.space);
            w.F32(s.x);
            w.F32(s.y);
            w.F32(s.z);
            w.F32(s.heading);
        }
        bool Get(Reader& r, GateSpot& s)
        {
            return r.U32(s.space) && r.F32(s.x) && r.F32(s.y) && r.F32(s.z) && r.F32(s.heading);
        }
        template <class E> bool Get(Reader& r, E& out, E last)
        {
            uint8_t v = 0;
            if (!r.U8(v) || v > static_cast<uint8_t>(last))
                return false;
            out = static_cast<E>(v);
            return true;
        }
    }

    Bytes Encode(const GateSay& m)
    {
        Writer w(MsgType::GateSay);
        w.U8(static_cast<uint8_t>(m.word));
        w.U8(m.gate);
        w.U8(static_cast<uint8_t>(m.ready));
        w.U8(static_cast<uint8_t>(m.where));
        Put(w, m.spot);
        return w.Take();
    }

    bool Decode(Reader& r, GateSay& m)
    {
        return Get(r, m.word, GateWord::Status) && r.U8(m.gate) && Get(r, m.ready, GateReady::NoPlace) &&
            Get(r, m.where, GateWhere::There) && Get(r, m.spot) && r.AtEnd() && (m.word != GateWord::Ask || m.spot.space);
    }

    Bytes Encode(const GateState& m)
    {
        Writer w(MsgType::GateState);
        w.Flag(m.on);
        w.U8(m.run);
        w.U8(static_cast<uint8_t>(m.phase));
        w.U8(static_cast<uint8_t>(m.why));
        w.U8(m.gate);
        w.U8(m.by);
        w.U8(m.who);
        Put(w, m.spot);
        return w.Take();
    }

    bool Decode(Reader& r, GateState& m)
    {
        return r.Flag(m.on) && r.U8(m.run) && Get(r, m.phase, GatePhase::Stopped) && Get(r, m.why, GateWhy::NotThere) &&
            r.U8(m.gate) && r.U8(m.by) && r.U8(m.who) && Get(r, m.spot) && r.AtEnd();
    }

    Bytes Encode(const HeadingTo& m)
    {
        Writer w(MsgType::HeadingTo);
        w.U32(m.space);
        w.F32(m.x);
        w.F32(m.y);
        return w.Take();
    }

    bool Decode(Reader& r, HeadingTo& m)
    {
        return r.U32(m.space) && r.F32(m.x) && r.F32(m.y) && r.AtEnd() && m.space != 0;
    }

    Bytes Encode(const DialogueLine& m)
    {
        Writer w(MsgType::DialogueLine);
        w.U32(m.info);
        w.Flag(m.onEnd);
        w.U32(m.speaker);
        w.U16(m.seq);
        WriteHeld(w, m.held, kMaxLineHeld);
        w.U16(m.heard);
        w.U16(m.stats.tagged);
        for (uint8_t v : m.stats.special)
            w.U8(v);
        return w.Take();
    }

    bool Decode(Reader& r, DialogueLine& m)
    {
        if (!r.U32(m.info) || !r.Flag(m.onEnd) || !r.U32(m.speaker) || !r.U16(m.seq) ||
            !ReadHeld(r, m.held, kMaxLineHeld) || !r.U16(m.heard) || !r.U16(m.stats.tagged) ||
            (m.stats.tagged >> TalkerStats::kSkills))
            return false;
        for (uint8_t& v : m.stats.special)
            if (!r.U8(v))
                return false;
        return IsSharedRef(m.info) && !IsMadeWhilePlaying(m.info) && IsSharedRef(m.speaker) && r.AtEnd();
    }

    Bytes Encode(const Greet& m)
    {
        Writer w(MsgType::Greet);
        w.U32(m.npc);
        w.U32(m.topic);
        return w.Take();
    }

    bool Decode(Reader& r, Greet& m)
    {
        return r.U32(m.npc) && r.U32(m.topic) && IsSharedRef(m.npc) && !IsMadeWhilePlaying(m.npc) &&
            !IsMadeWhilePlaying(m.topic) && r.AtEnd();
    }

    Bytes Encode(const Subtitle& m)
    {
        Writer w(MsgType::Subtitle);
        w.U8(m.playerId);
        w.U32(m.speaker);
        w.U8(m.stop ? 1 : m.reply ? 2 : 0);
        if (m.stop)
            return w.Take();
        w.U32(m.topic);
        w.U32(m.info);
        w.U8(m.response);
        w.String(m.text, kMaxSubtitleLength);
        return w.Take();
    }

    bool Decode(Reader& r, Subtitle& m)
    {
        uint8_t stop;
        if (!r.U8(m.playerId) || !r.U32(m.speaker) || !IsSharedRef(m.speaker) || !r.U8(stop) || stop > 2)
            return false;
        m.stop = stop == 1;
        m.reply = stop == 2;
        m.topic = m.info = 0;
        m.response = 0;
        m.text.clear();
        if (m.stop)
            return r.AtEnd();
        auto line = [](uint32_t id) { return IsSharedRef(id) && !IsMadeWhilePlaying(id); };
        return r.U32(m.topic) && r.U32(m.info) && ((m.topic == 0 && m.info == 0) || (line(m.topic) && line(m.info))) &&
            r.U8(m.response) && r.String(m.text, kMaxSubtitleLength) &&
            !m.text.empty() && r.AtEnd();
    }

    namespace
    {
        bool Hours(Reader& r, uint8_t& out, bool zeroOk)
        {
            return r.U8(out) && out <= kMaxWaitHours && (zeroOk || out >= 1);
        }
    }

    Bytes Encode(const WaitAsk& m)
    {
        Writer w(MsgType::WaitAsk);
        w.U8(m.hours);
        w.Flag(m.sleep);
        return w.Take();
    }

    bool Decode(Reader& r, WaitAsk& m)
    {
        return Hours(r, m.hours, true) && r.Flag(m.sleep) && r.AtEnd();
    }

    Bytes Encode(const WaitVote& m)
    {
        Writer w(MsgType::WaitVote);
        w.U8(m.requester);
        w.U8(m.hours);
        w.Flag(m.sleep);
        return w.Take();
    }

    bool Decode(Reader& r, WaitVote& m)
    {
        return r.U8(m.requester) && Hours(r, m.hours, false) && r.Flag(m.sleep) && r.AtEnd();
    }

    Bytes Encode(const WaitAnswer& m)
    {
        Writer w(MsgType::WaitAnswer);
        w.Flag(m.yes);
        return w.Take();
    }

    bool Decode(Reader& r, WaitAnswer& m)
    {
        return r.Flag(m.yes) && r.AtEnd();
    }

    Bytes Encode(const WaitResult& m)
    {
        Writer w(MsgType::WaitResult);
        w.U8(m.requester);
        w.Flag(m.passed);
        w.U8(m.hours);
        w.Flag(m.sleep);
        w.U8(m.refusedBy);
        return w.Take();
    }

    bool Decode(Reader& r, WaitResult& m)
    {
        return r.U8(m.requester) && r.Flag(m.passed) && Hours(r, m.hours, !m.passed) && r.Flag(m.sleep) &&
            r.U8(m.refusedBy) && r.AtEnd();
    }

    Bytes Encode(const GameTime& m)
    {
        Writer w(MsgType::GameTime);
        w.F32(m.daysPassed);
        w.F32(m.hour);
        w.U8(m.day);
        w.U8(m.month);
        w.U16(m.year);
        return w.Take();
    }

    bool Decode(Reader& r, GameTime& m)
    {
        return r.F32(m.daysPassed) && m.daysPassed >= 0 && m.daysPassed <= 100000 && r.F32(m.hour) && m.hour >= 0 &&
            m.hour <= 24 && r.U8(m.day) && m.day >= 1 && m.day <= 31 && r.U8(m.month) && m.month <= 11 &&
            r.U16(m.year) && r.AtEnd();
    }

    Bytes Encode(const SaveOrder& m)
    {
        Writer w(MsgType::SaveOrder);
        w.Flag(m.load);
        w.String(m.name, kMaxSaveOrderName);
        w.U32(m.age);
        return w.Take();
    }

    bool Decode(Reader& r, SaveOrder& m)
    {
        return r.Flag(m.load) && r.String(m.name, kMaxSaveOrderName) && !m.name.empty() && r.U32(m.age) && r.AtEnd();
    }

    Bytes Encode(const CompanionStates& m)
    {
        Writer w(MsgType::CompanionStates);
        size_t count = w.Count8(m.companions.size(), kMaxCompanions);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.companions[i].ref);
            w.U8(m.companions[i].leader);
        }
        return w.Take();
    }

    bool Decode(Reader& r, CompanionStates& m)
    {
        uint8_t count;
        if (!r.U8(count) || count > kMaxCompanions)
            return false;
        m.companions.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            CompanionState& c = m.companions[i];
            if (!r.U32(c.ref) || !IsSharedRef(c.ref) || !r.U8(c.leader) ||
                (c.leader > kMaxPlayerId && c.leader != kCompanionWaiting))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (m.companions[j].ref == c.ref)
                    return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const CompanionOrder& m)
    {
        Writer w(MsgType::CompanionOrder);
        w.U32(m.ref);
        w.U8(static_cast<uint8_t>(m.order));
        return w.Take();
    }

    bool Decode(Reader& r, CompanionOrder& m)
    {
        uint8_t order;
        if (!r.U32(m.ref) || !IsSharedRef(m.ref) || !r.U8(order) || order < 1 || order > 2 || !r.AtEnd())
            return false;
        m.order = static_cast<CompanionOrderKind>(order);
        return true;
    }

    Bytes Encode(const RadioLine& m)
    {
        Writer w(MsgType::RadioLine);
        w.U32(m.station);
        w.U32(m.info);
        w.U32(m.seq);
        w.U32(m.elapsed);
        w.U8(m.part);
        size_t count = w.Count8(m.run.size(), kMaxRadioRun);
        for (size_t i = 0; i < count; ++i)
        {
            w.U32(m.run[i].topic);
            w.U32(m.run[i].info);
        }
        return w.Take();
    }

    bool Decode(Reader& r, RadioLine& m)
    {
        uint8_t count = 0;
        if (!(r.U32(m.station) && IsSharedRef(m.station) && !IsMadeWhilePlaying(m.station) && r.U32(m.info) &&
                m.info != 0 && !IsMadeWhilePlaying(m.info) && r.U32(m.seq) && r.U32(m.elapsed) &&
                m.elapsed < 3600000 && r.U8(m.part) && m.part < 64 && r.U8(count) && count <= kMaxRadioRun))
            return false;
        m.run.clear();
        for (uint8_t i = 0; i < count; ++i)
        {
            RadioPick pick;
            if (!r.U32(pick.topic) || IsMadeWhilePlaying(pick.topic) || !r.U32(pick.info) || pick.info == 0 ||
                IsMadeWhilePlaying(pick.info))
                return false;
            m.run.push_back(pick);
        }
        return r.AtEnd();
    }

    Bytes Encode(const PlayerHit& m)
    {
        Writer w(MsgType::PlayerHit);
        w.U8(m.target);
        w.F32(m.damage);
        return w.Take();
    }

    bool Decode(Reader& r, PlayerHit& m)
    {
        return r.U8(m.target) && r.F32(m.damage) && m.damage > 0 && r.AtEnd();
    }

    Bytes Encode(const VoiceData& m)
    {
        Writer w(MsgType::VoiceData);
        w.U8(m.player);
        size_t size = w.Count16(m.data.size(), kMaxVoiceBytes);
        w.Block(m.data.data(), size);
        return w.Take();
    }

    bool Decode(Reader& r, VoiceData& m)
    {
        uint16_t size = 0;
        if (!r.U8(m.player) || !r.U16(size) || size == 0 || size > kMaxVoiceBytes)
            return false;
        m.data.resize(size);
        return r.Block(m.data.data(), size) && r.AtEnd();
    }

    bool PlayerLooks::operator==(const PlayerLooks& o) const
    {
        return female == o.female && race == o.race && hair == o.hair && eyes == o.eyes && hairLength == o.hairLength &&
            hairColor == o.hairColor && std::equal(face, face + kFaceValues, o.face) && headParts == o.headParts &&
            name == o.name;
    }

    Bytes Encode(const PlayerLooks& m)
    {
        Writer w(MsgType::PlayerLooks);
        w.U8(m.player);
        w.Flag(m.female);
        w.U32(m.race);
        w.U32(m.hair);
        w.U32(m.eyes);
        w.F32(m.hairLength);
        w.U32(m.hairColor);
        for (float v : m.face)
            w.F32(v);
        size_t parts = w.Count8(m.headParts.size(), kMaxHeadParts);
        for (size_t i = 0; i < parts; ++i)
            w.U32(m.headParts[i]);
        w.String(m.name, kMaxNameLength);
        return w.Take();
    }

    bool Decode(Reader& r, PlayerLooks& m)
    {
        uint8_t parts = 0;
        if (!r.U8(m.player) || !r.Flag(m.female) || !r.U32(m.race) || !r.U32(m.hair) || !r.U32(m.eyes) ||
            !r.F32(m.hairLength) || m.hairLength < 0 || m.hairLength > 10 ||
            !r.U32(m.hairColor))
            return false;
        for (float& v : m.face)
            if (!r.F32(v) || v < -kMaxFaceValue || v > kMaxFaceValue)
                return false;
        if (!r.U8(parts) || parts > kMaxHeadParts)
            return false;
        m.headParts.resize(parts);
        for (uint32_t& p : m.headParts)
            if (!r.U32(p) || !p || IsMadeWhilePlaying(p))
                return false;
        if (!r.String(m.name, kMaxNameLength))
            return false;
        for (char c : m.name)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
                return false;
        return !IsMadeWhilePlaying(m.race) && !IsMadeWhilePlaying(m.hair) && !IsMadeWhilePlaying(m.eyes) && r.AtEnd();
    }

    Bytes Encode(const NpcPile& m)
    {
        Writer w(MsgType::NpcPile);
        w.U32(m.ref);
        w.U8(m.kind);
        return w.Take();
    }

    bool Decode(Reader& r, NpcPile& m)
    {
        return r.U32(m.ref) && IsSharedRef(m.ref) && r.U8(m.kind) && m.kind >= kPileGoo && m.kind <= kPileLast &&
            r.AtEnd();
    }

    Bytes Encode(const Fighting& m)
    {
        Writer w(MsgType::Fighting);
        w.Flag(m.fighting);
        return w.Take();
    }

    bool Decode(Reader& r, Fighting& m)
    {
        if (!r.Flag(m.fighting) || !r.AtEnd())
            return false;
        return true;
    }

    Bytes Encode(const MineChange& m)
    {
        Writer w(MsgType::MineChange);
        w.U32(m.ref);
        w.U8(m.state);
        return w.Take();
    }

    bool Decode(Reader& r, MineChange& m)
    {
        return r.U32(m.ref) && IsSharedRef(m.ref) && !IsMadeWhilePlaying(m.ref) && r.U8(m.state) &&
            m.state >= kMineOff && m.state <= kMineBlown && r.AtEnd();
    }

    Bytes Encode(const ChatLine& m)
    {
        Writer w(MsgType::ChatLine);
        w.U8(m.player);
        w.String(m.text, kMaxChatText);
        w.U8(m.style.voice);
        w.U8(m.style.variant);
        w.U8(static_cast<uint8_t>(m.style.pitch));
        w.U8(static_cast<uint8_t>(m.style.speed));
        w.U8(m.style.effect);
        return w.Take();
    }

    bool Decode(Reader& r, ChatLine& m)
    {
        uint8_t pitch = 0, speed = 0;
        if (!(r.U8(m.player) && r.String(m.text, kMaxChatText) && !m.text.empty() && r.U8(m.style.voice) &&
                r.U8(m.style.variant) && r.U8(pitch) && r.U8(speed) && r.U8(m.style.effect) && r.AtEnd()))
            return false;
        m.style.pitch = static_cast<int8_t>(pitch);
        m.style.speed = static_cast<int8_t>(speed);
        return m.style.Valid();
    }

    Bytes Encode(const Mark& m)
    {
        Writer w(MsgType::Mark);
        w.U8(static_cast<uint8_t>(m.kind));
        w.U8(m.player);
        w.U32(m.id);
        w.U32(m.press);
        w.U16(m.number < kMaxMarkNumber ? m.number : kMaxMarkNumber);
        w.U32(m.agoMs < kMaxMarkAgoMs ? m.agoMs : kMaxMarkAgoMs);
        w.Flag(m.ok);
        w.String(m.text, coop::kMaxChatLength);
        return w.Take();
    }

    bool Decode(Reader& r, Mark& m)
    {
        uint8_t kind = 0;
        if (!r.U8(kind) || !r.U8(m.player) || !r.U32(m.id) || !r.U32(m.press) || !r.U16(m.number) || !r.U32(m.agoMs) ||
            !r.Flag(m.ok) || !r.String(m.text, coop::kMaxChatLength) || !r.AtEnd())
            return false;
        if (kind < static_cast<uint8_t>(MarkKind::Press) || kind > static_cast<uint8_t>(MarkKind::Note) || !m.id ||
            !m.press || m.number > kMaxMarkNumber || m.agoMs > kMaxMarkAgoMs)
            return false;
        m.kind = static_cast<MarkKind>(kind);
        m.text = coop::CleanChat(m.text);
        return m.kind != MarkKind::Note || !m.text.empty();
    }

    namespace
    {
        void Put64(Writer& w, uint64_t v)
        {
            w.U32(static_cast<uint32_t>(v));
            w.U32(static_cast<uint32_t>(v >> 32));
        }
        bool Get64(Reader& r, uint64_t& v)
        {
            uint32_t low = 0, high = 0;
            if (!r.U32(low) || !r.U32(high))
                return false;
            v = static_cast<uint64_t>(high) << 32 | low;
            return true;
        }
    }

    Bytes Encode(const HostScreen& m)
    {
        Writer w(MsgType::HostScreen);
        w.U32(m.forced);
        size_t count = w.Count8(m.effects.size(), kMaxScreenEffects);
        for (size_t i = 0; i < count; ++i)
            w.U32(m.effects[i]);
        return w.Take();
    }
    bool Decode(Reader& r, HostScreen& m)
    {
        uint8_t count = 0;
        if (!r.U32(m.forced) || !r.U8(count) || count > kMaxScreenEffects)
            return false;
        m.effects.resize(count);
        for (uint32_t& effect : m.effects)
            if (!r.U32(effect))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const ClockAsk& m)
    {
        Writer w(MsgType::ClockAsk);
        Put64(w, m.sent);
        return w.Take();
    }
    bool Decode(Reader& r, ClockAsk& m) { return Get64(r, m.sent) && r.AtEnd(); }

    Bytes Encode(const ClockAnswer& m)
    {
        Writer w(MsgType::ClockAnswer);
        Put64(w, m.sent);
        Put64(w, m.host);
        return w.Take();
    }
    bool Decode(Reader& r, ClockAnswer& m) { return Get64(r, m.sent) && Get64(r, m.host) && r.AtEnd(); }

    Bytes Encode(const Ping& m)
    {
        Writer w(MsgType::Ping);
        w.U8(m.player);
        w.U8(static_cast<uint8_t>(m.kind));
        w.U32(m.target);
        w.U32(m.space);
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        w.String(m.name, kMaxPingName);
        return w.Take();
    }

    bool Decode(Reader& r, Ping& m)
    {
        uint8_t kind = 0;
        if (!(r.U8(m.player) && r.U8(kind) && r.U32(m.target) && r.U32(m.space) && r.F32(m.x) && r.F32(m.y) && r.F32(m.z) &&
                r.String(m.name, kMaxPingName) && r.AtEnd()))
            return false;
        if (kind >= static_cast<uint8_t>(PingKind::Count) || m.space == 0 || m.name.empty())
            return false;
        m.kind = static_cast<PingKind>(kind);
        if (m.kind == PingKind::Friend)
            return m.target < 256;
        return m.kind != PingKind::Spot || m.target == 0;
    }

    Bytes Encode(const PlayerCommand& m)
    {
        Writer w(MsgType::PlayerCommand);
        w.U8(static_cast<uint8_t>(m.kind));
        w.U32(m.form);
        w.U32(m.ref);
        for (int32_t v : m.n)
            w.U32(static_cast<uint32_t>(v));
        w.U8(m.flags);
        return w.Take();
    }

    bool Decode(Reader& r, PlayerCommand& m)
    {
        uint8_t kind;
        if (!r.U8(kind) || kind < 1 || kind > static_cast<uint8_t>(PlayerCommandKind::Last) || !r.U32(m.form) ||
            IsMadeWhilePlaying(m.form) || !r.U32(m.ref) || IsMadeWhilePlaying(m.ref) || m.ref == 0x14)
            return false;
        for (int32_t& v : m.n)
        {
            uint32_t raw;
            if (!r.U32(raw))
                return false;
            v = static_cast<int32_t>(raw);
            if (v > kMaxPlayerCommandNumber || v < -kMaxPlayerCommandNumber)
                return false;
        }
        m.kind = static_cast<PlayerCommandKind>(kind);
        if (!r.U8(m.flags) || !r.AtEnd())
            return false;
        return (m.flags & ~PlayerCommandFlagsAllowed(m.kind)) == 0;
    }

    Bytes Encode(const DesyncReport& m)
    {
        Writer w(MsgType::DesyncReport);
        w.U16(m.npcs);
        w.U16(m.items);
        w.U16(m.doors);
        w.U16(m.quests);
        w.U16(m.weather);
        size_t count = w.Count8(m.started.size(), kMaxDesyncLines);
        for (size_t i = 0; i < count; ++i)
        {
            std::string line = m.started[i];
            for (char& c : line)   // a line with one of these is refused, whatever a name holds
                if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
                    c = ' ';
            w.String(line, kMaxDesyncLineLength);
        }
        return w.Take();
    }

    bool Decode(Reader& r, DesyncReport& m)
    {
        uint8_t count;
        if (!r.U16(m.npcs) || m.npcs > kMaxDesyncCount || !r.U16(m.items) || m.items > kMaxDesyncCount ||
            !r.U16(m.doors) || m.doors > kMaxDesyncCount || !r.U16(m.quests) || m.quests > kMaxDesyncCount ||
            !r.U16(m.weather) || m.weather > kMaxDesyncCount || !r.U8(count) || count > kMaxDesyncLines)
            return false;
        m.started.resize(count);
        for (std::string& line : m.started)
            if (!r.String(line, kMaxDesyncLineLength))
                return false;
        return r.AtEnd();
    }

    Bytes Encode(const ExplosionAt& m)
    {
        Writer w(MsgType::ExplosionAt);
        w.U32(m.form);
        w.U32(m.space);
        w.F32(m.x);
        w.F32(m.y);
        w.F32(m.z);
        return w.Take();
    }

    bool Decode(Reader& r, ExplosionAt& m)
    {
        return r.U32(m.form) && m.form != 0 && !IsMadeWhilePlaying(m.form) && r.U32(m.space) && m.space != 0 &&
            r.F32(m.x) && r.F32(m.y) && r.F32(m.z) && r.AtEnd();
    }

    Bytes Encode(const ModsMatch& m)
    {
        Writer w(MsgType::ModsMatch);
        w.String(m.hostName, kMaxNameLength);
        w.String(m.save, kMaxSaveOrderName);
        w.U32(m.age);
        return w.Take();
    }

    bool Decode(Reader& r, ModsMatch& m)
    {
        return r.String(m.hostName, kMaxNameLength) && !m.hostName.empty() && r.String(m.save, kMaxSaveOrderName) &&
            r.U32(m.age) && r.AtEnd();
    }

    Bytes Encode(const Freeze& m)
    {
        Writer w(MsgType::Freeze);
        w.Flag(m.frozen);
        w.U8(m.waitingFor);
        return w.Take();
    }

    bool Decode(Reader& r, Freeze& m)
    {
        return r.Flag(m.frozen) && r.U8(m.waitingFor) && r.AtEnd();
    }

    bool IsPlainModFileName(const std::string& name, ModKind kind)
    {
        const char* ext = kind == ModKind::Plugin ? nullptr : kind == ModKind::Archive ? ".bsa" : ".dll";
        if (name.size() < 5 || name.size() > kMaxModFileNameLength || name.front() == '.' || name.front() == ' ' ||
            name.back() == '.' || name.back() == ' ')
            return false;
        for (unsigned char c : name)
            if (c < 0x20 || c == 0x7F || std::strchr("\\/:*?\"<>|", c))
                return false;
        std::string end = name.substr(name.size() - 4);
        if (ext ? _stricmp(end.c_str(), ext) != 0 : _stricmp(end.c_str(), ".esm") != 0 && _stricmp(end.c_str(), ".esp") != 0)
            return false;
        std::string stem = name.substr(0, name.find('.'));
        while (!stem.empty() && stem.back() == ' ')
            stem.pop_back();
        static const char* const kDevices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
        for (const char* device : kDevices)
            if (_stricmp(stem.c_str(), device) == 0)
                return false;
        if (stem.size() == 4 && (_strnicmp(stem.c_str(), "COM", 3) == 0 || _strnicmp(stem.c_str(), "LPT", 3) == 0))
        {
            unsigned char digit = static_cast<unsigned char>(stem[3]);
            if ((digit >= '0' && digit <= '9') || digit == 0xB9 || digit == 0xB2 || digit == 0xB3)
                return false;
        }
        return true;
    }

    Bytes Encode(const ModFiles& m)
    {
        Writer w(MsgType::ModFiles);
        size_t count = m.files.size() < kModFilesPerMessage ? m.files.size() : kModFilesPerMessage;
        w.Flag(m.last);
        w.U16(static_cast<uint16_t>(count));
        for (size_t i = 0; i < count; ++i)
        {
            const ModFile& f = m.files[i];
            w.String(f.name, kMaxModFileNameLength);
            w.U8(static_cast<uint8_t>(f.kind));
            w.U32(static_cast<uint32_t>(f.size));
            w.U32(static_cast<uint32_t>(f.size >> 32));
            w.Flag(f.hashed);
            if (f.hashed)
                w.Block(f.hash.data(), f.hash.size());
        }
        return w.Take();
    }

    bool Decode(Reader& r, ModFiles& m)
    {
        uint16_t count;
        if (!r.Flag(m.last) || !r.U16(count) || count > kModFilesPerMessage)
            return false;
        m.files.resize(count);
        for (ModFile& f : m.files)
        {
            uint8_t kind;
            uint32_t low, high;
            if (!r.String(f.name, kMaxModFileNameLength) || !r.U8(kind) || kind > 2 || !r.U32(low) || !r.U32(high) ||
                !r.Flag(f.hashed))
                return false;
            f.kind = static_cast<ModKind>(kind);
            f.size = (uint64_t(high) << 32) | low;
            if (f.size > kMaxModFileSize || !IsPlainModFileName(f.name, f.kind) ||
                (f.hashed && !r.Block(f.hash.data(), f.hash.size())))
                return false;
        }
        return r.AtEnd();
    }

    Bytes Encode(const ModFileAsk& m)
    {
        Writer w(MsgType::ModFileAsk);
        w.U16(m.index);
        w.U32(static_cast<uint32_t>(m.offset));
        w.U32(static_cast<uint32_t>(m.offset >> 32));
        return w.Take();
    }

    bool Decode(Reader& r, ModFileAsk& m)
    {
        uint32_t low, high;
        if (!r.U16(m.index) || !r.U32(low) || !r.U32(high) || !r.AtEnd())
            return false;
        m.offset = (uint64_t(high) << 32) | low;
        return m.offset % kModPieceSize == 0;
    }

    Bytes Encode(const ModPiece& m)
    {
        Writer w(MsgType::ModPiece);
        w.U16(m.index);
        w.U32(static_cast<uint32_t>(m.offset));
        w.U32(static_cast<uint32_t>(m.offset >> 32));
        w.Flag(m.ok);
        size_t size = m.data.size() < kModPieceSize ? m.data.size() : kModPieceSize;
        w.U32(static_cast<uint32_t>(size));
        w.Block(m.data.data(), size);
        return w.Take();
    }

    bool Decode(Reader& r, ModPiece& m)
    {
        uint32_t low, high, size;
        if (!r.U16(m.index) || !r.U32(low) || !r.U32(high) || !r.Flag(m.ok) || !r.U32(size) ||
            size > kModPieceSize)
            return false;
        m.offset = (uint64_t(high) << 32) | low;
        m.data.resize(size);
        return (size == 0 || r.Block(m.data.data(), size)) && r.AtEnd();
    }
}
