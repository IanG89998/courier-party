// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/desync.h"
#include "net/protocol.h"

#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace coop
{
    constexpr float kItemMoveDistance = 32;
    constexpr float kItemTurnAngle = 0.35f;
    constexpr float kItemNudge = 2;
    constexpr float kItemNudgeAngle = 0.03f;
    // One game leads an item's place at a time, and the host's game decides which. A friend's game leads only what its
    // player carries, has just let go of, dropped or pushed, until it lies still; all else goes to the host's place.
    constexpr uint32_t kOwnItemMs = 2000;        // lying still this long, a friend stops leading an item
    constexpr uint32_t kMaxLooseMs = 10000;      // or this long after its player let go of it, still or not
    constexpr uint32_t kLedWordMs = 1000;        // what the host said up to this long after that may be older news
    constexpr uint32_t kMaxFollowTries = 3;      // moves to one place of the host's that our game's physics undoes
    constexpr uint32_t kHeldResendMs = 2000;
    constexpr uint32_t kHostItemStaleMs = 7000;
    constexpr size_t kMaxKnownItems = 4000;
    // after our pick-up, the host's game has this long to say the item is gone; if it still says it is there after
    // that (it refused the pick-up, or gave the ID to a new item), the host's item is shown here again
    constexpr uint32_t kTakeSettleMs = 4000;
    // Copies that are in our save are known again after a load by their ID, kind and place, for this long after the
    // first look. An ID alone isn't enough: the game gives it to something else.
    constexpr uint32_t kKnowAgainMs = 15000;
    constexpr float kKnowAgainDistance = 200;

    // The game counts every light as an item, but only one with "can be carried" set can be picked up: a lamp fixed
    // to a wall or ceiling isn't an item to share
    constexpr uint8_t kLightForm = 0x1E;
    constexpr uint32_t kLightCarried = 2;
    constexpr bool IsFixtureLight(uint8_t formType, uint32_t lightFlags)
    {
        return formType == kLightForm && !(lightFlags & kLightCarried);
    }

    struct LocalItem
    {
        uint32_t ref = 0;
        uint32_t base = 0;
        int32_t count = 1;
        bool present = true;
        float x = 0, y = 0, z = 0;
        bool nearMe = false;
        float rx = 0, ry = 0, rz = 0;
        bool held = false;
        bool following = false;
        bool movable = false;
        bool deleted = false;
        uint32_t parent = 0;
        bool parentOn = false;
        uint8_t health = net::kNoCondition;
        uint8_t mods = 0;
        bool byMe = false;   // our player may have moved it: walked into it, pushed it with what it carries, shot it
    };

    struct ItemPose
    {
        float x = 0, y = 0, z = 0, rx = 0, ry = 0, rz = 0;
        bool Differs(const ItemPose& other, float distance, float angle) const;
    };

    struct ItemActions
    {
        std::vector<net::ItemState> make;
        std::vector<uint32_t> remove;
        std::map<uint32_t, uint32_t> removeKinds;   // what each of those is, so that nothing else with its ID goes
        std::vector<uint32_t> enable;
        struct Parent { uint32_t ref; bool on; };
        std::vector<Parent> parents;
        struct Move
        {
            uint32_t ref;
            float x, y, z;
            float rx = 0, ry = 0, rz = 0;
            bool held = false;
        };
        std::vector<Move> move;
        std::vector<net::ItemTake> takes;
        std::vector<net::ItemDrop> drops;
        std::vector<net::ItemTake> notTaken;   // went near us in our game alone: not sent, the host's comes back
        std::vector<net::ItemDrop> notDropped;   // made near us by our game alone: removed here, not sent
        std::vector<net::ItemMove> moved;
        std::vector<net::ItemCount> refunds;   // drops the host's game couldn't place: our player gets them back
        bool letGo = false;   // our player carries what the host's player carries: the host's keeps it
        std::vector<Disagreement> differ;
    };

    class FriendItems
    {
    public:
        void Heard(const net::ItemState& host, uint32_t now = 0);
        // what our player holds, by kind, read with the items Look gets next: only what our player's inventory
        // gained is sent as a pick-up, and only what it lost as a drop (without it, every one is)
        void Holding(const std::map<uint32_t, int32_t>& counts);
        ItemActions Look(const std::vector<LocalItem>& local, bool sameArea = true, uint32_t now = 0);
        void SetMyPlace(uint32_t place) { m_myPlace = place; }
        void Made(uint32_t hostRef, uint32_t ourRef);
        // the host's answer to our drop: our own item becomes the copy of its item
        void Dropped(uint32_t seq, uint32_t hostRef, uint32_t now = 0);
        uint32_t OurRefOf(uint32_t hostRef) const;
        uint32_t HostRefOf(uint32_t ourRef) const;
        void Clear();
        // a save loads here: forgets all, but knows a copy again that lies there after the load as it did before
        void Loading();
        size_t Copies() const { return m_copies.size(); }

    private:
        std::map<uint32_t, net::ItemState> m_host;
        std::map<uint32_t, uint32_t> m_heardAt;
        std::map<uint32_t, uint32_t> m_copies;
        struct Seen
        {
            bool present; int32_t count; uint32_t base; bool nearMe; ItemPose pose; bool movable;
            uint8_t health = net::kNoCondition; uint8_t mods = 0;
        };
        std::map<uint32_t, Seen> m_seen;
        struct Own { ItemPose sent; bool held = false; uint32_t movedAt = 0, sentAt = 0, looseAt = 0; };
        std::map<uint32_t, Own> m_own;
        std::map<uint32_t, uint32_t> m_ledUntil;
        std::set<uint32_t> m_holding;
        std::set<uint32_t> m_landing;   // let go of on the host's side: followed closely until it lies still there
        struct Follow { uint32_t word = 0; ItemPose to; uint32_t tries = 0; };
        std::map<uint32_t, Follow> m_followed;
        // our drops the host hasn't answered yet, by number; ref 0: it no longer lies here
        struct Drop { uint32_t ref = 0; net::ItemDrop drop; bool taken = false, refused = false; net::ItemTake take; };
        std::map<uint32_t, Drop> m_waiting;
        uint32_t m_lastDrop = 0;
        std::map<uint32_t, uint32_t> m_boundAt;   // items of ours made the host's, of which it has said nothing yet
        std::vector<net::ItemTake> m_lateTakes;
        Drop* WaitingDrop(uint32_t ourRef);
        void Forget(uint32_t ourRef);
        std::set<uint32_t> m_removed;
        std::set<uint32_t> m_taken;
        std::set<uint32_t> m_switchedOn;
        std::map<uint32_t, uint32_t> m_goneHere;
        struct ParentGap { uint32_t firstWord = 0; bool asked = false; };
        std::map<uint32_t, ParentGap> m_parentGaps;
        void Taken(uint32_t ourRef, uint32_t hostRef);
        struct Before { uint32_t hostRef = 0, base = 0; ItemPose pose; };
        std::map<uint32_t, Before> m_before;   // our copies before the load, by our ref
        uint32_t m_beforeUntil = 0;
        void KnowAgain(const std::vector<LocalItem>& local, uint32_t now);
        std::map<uint32_t, uint32_t> m_takenAt;   // the host's ref of each of our pick-ups: when
        bool HostKept(uint32_t hostRef) const;
        std::map<uint32_t, int32_t> m_inventory, m_inventoryBefore;
        bool m_hasInventory = false, m_hasInventoryBefore = false;
        bool m_started = false;
        uint32_t m_myPlace = 0;
    };
}
