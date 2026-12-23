// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

// Faction armour. In the game a disguise is one relation for everyone in the player's faction: the armour's script allies
// PlayerFaction with the armour's faction (whose members are fooled) and puts the player in the faction its enemies
// hate. Friends' characters are in PlayerFaction too, so the host's armour covered them and theirs did nothing. Here is
// what those relations are for one friend's character, from what that friend wears; nothing in the game is changed.
namespace coop
{
    constexpr uint32_t kDisguiseNcr = 1, kDisguiseLegion = 2, kDisguiseBrotherhood = 4, kDisguiseKhans = 8,
        kDisguisePowder = 16, kDisguiseWhiteGlove = 32;

    struct DisguiseKind
    {
        uint32_t bit;
        uint32_t script;    // the armour's own
        uint32_t fooled;    // whose members take the wearer for one of theirs
        uint32_t hated;     // the wearer is in it too: the ones it's hated by (0: none)
        uint32_t sniffers;  // its officers and dogs, who see through it from close by
    };
    constexpr DisguiseKind kDisguises[] = {
        {kDisguiseNcr, 0x0012B03C, 0x00134B6C, 0x00134B47, 0x0012676F},
        {kDisguiseLegion, 0x001264EB, 0x00134B6E, 0x00134B49, 0x001252C7},
        {kDisguiseBrotherhood, 0x00134B6F, 0x00134B6A, 0x00134B4A, 0x00141AA1},
        {kDisguiseKhans, 0x00134B70, 0x00134B6B, 0x00134B48, 0x00141AA2},
        {kDisguisePowder, 0x00134B71, 0x00134B6D, 0x00134B4B, 0x00141AA3},
        {kDisguiseWhiteGlove, 0x00163116, 0x00163115, 0, 0x0016311B},
    };
    constexpr uint32_t kDisguisePlayerFaction = 0x0001B2A4, kDisguiseNcrFaction = 0x000A46E7;
    constexpr uint32_t kDisguiseBrotherhoodFaction = 0x0001D3FE, kDisguiseKhansFaction = 0x000E78C5;

    // The White Glove Society's takes the mask and one of two outfits; the others, any piece
    constexpr uint32_t kWhiteGloveMask = 0x001168A4, kWhiteGloveFormal = 0x001258C2, kWhiteGloveArmor = 0x00163119;

    // each: script(form) gives the armour's script, 0 for none
    template <typename Items, typename ScriptOf>
    uint32_t DisguiseOf(const Items& worn, ScriptOf script)
    {
        uint32_t bits = 0;
        bool mask = false, outfit = false;
        for (uint32_t item : worn)
        {
            mask |= item == kWhiteGloveMask;
            outfit |= item == kWhiteGloveFormal || item == kWhiteGloveArmor;
            uint32_t id = script(item);
            for (const DisguiseKind& k : kDisguises)
                if (id == k.script && k.bit != kDisguiseWhiteGlove)
                    bits |= k.bit;
        }
        return mask && outfit ? bits | kDisguiseWhiteGlove : bits;
    }

    // The Brotherhood or the Khans have joined the NCR: the armour of one covers the wearer with the other
    inline uint32_t WithTruces(uint32_t worn, bool brotherhoodJoined, bool khansJoined)
    {
        uint32_t bits = worn;
        if (brotherhoodJoined && (worn & (kDisguiseNcr | kDisguiseBrotherhood)))
            bits |= kDisguiseNcr | kDisguiseBrotherhood;
        if (khansJoined && (worn & (kDisguiseNcr | kDisguiseKhans)))
            bits |= kDisguiseNcr | kDisguiseKhans;
        return bits;
    }

    // The game's reactions, and how it makes one of many pairs of factions: an ally among them wins
    constexpr int kReactNeutral = 0, kReactEnemy = 1, kReactAlly = 2, kReactFriend = 3;
    inline int FoldReaction(int so_far, int pair)
    {
        if (so_far == kReactNeutral || (so_far == kReactEnemy && pair != kReactNeutral) ||
            (so_far == kReactFriend && pair == kReactAlly))
            return pair;
        return so_far;
    }

    // Officers and dogs. While our player is disguised the game takes those within 25 feet out of the faction its armour
    // fools, every frame and for good. For a friend each game remembers who came that close to them instead, for as long
    // as they wear it: nothing of the NPC is changed.
    constexpr float kSeeThroughDistance = 25 * 21.333f;
    inline bool SeesThroughDisguises(uint32_t faction)
    {
        for (const DisguiseKind& k : kDisguises)
            if (faction == k.sniffers)
                return true;
        return false;
    }

    // One pair of factions, a and b, between a friend's character in this disguise (with truces) and someone else. fold
    // is the game's own (so far, a, b). Every pair with PlayerFaction in it, which the character is always in, also
    // stands for the factions the disguise puts it in. seenThrough: this one isn't fooled.
    template <typename Fold>
    int DisguisedPair(int soFar, uint32_t a, uint32_t b, uint32_t disguise, bool seenThrough, Fold fold)
    {
        bool first = a == kDisguisePlayerFaction, second = b == kDisguisePlayerFaction;
        if (first == second)
            return fold(soFar, a, b);
        uint32_t other = first ? b : a;
        bool armour = false;
        for (const DisguiseKind& k : kDisguises)
            if (other == k.fooled)
            {
                // what the game has for this pair is our player's own disguise
                armour = true;
                soFar = FoldReaction(soFar, (disguise & k.bit) && !seenThrough ? kReactAlly : kReactNeutral);
            }
        if (!armour)
            soFar = fold(soFar, a, b);
        for (const DisguiseKind& k : kDisguises)
        {
            if (!(disguise & k.bit) || !k.hated)
                continue;
            // with a truce the armour's script allies the two sides for good; ours only while it's worn
            bool truce = (disguise & kDisguiseNcr) &&
                (((disguise & kDisguiseBrotherhood) && ((k.bit == kDisguiseNcr && other == kDisguiseBrotherhoodFaction) ||
                    (k.bit == kDisguiseBrotherhood && other == kDisguiseNcrFaction))) ||
                 ((disguise & kDisguiseKhans) && ((k.bit == kDisguiseNcr && other == kDisguiseKhansFaction) ||
                    (k.bit == kDisguiseKhans && other == kDisguiseNcrFaction))));
            soFar = truce ? FoldReaction(soFar, kReactAlly) : first ? fold(soFar, k.hated, other) :
                fold(soFar, other, k.hated);
        }
        return soFar;
    }

    // While our player is disguised their armour's script keeps their reputations with these in a quest's variables and
    // clears the real ones; taking the armour off gives back the kept plus what came in meanwhile.
    constexpr uint32_t kDisguiseQuest = 0x001411A8, kDisguiseWornVar = 14;
    struct KeptReputation { uint32_t reputation, infamyVar, fameVar; };
    constexpr uint32_t kWhiteGloveReputation = 0x00116F16;   // cleared too, but the game keeps nothing of it
    constexpr KeptReputation kKeptReputations[] = {
        {0x000F43DE, 2, 3}, {0x000F43DD, 4, 5}, {0x0011E662, 6, 7}, {0x0011989B, 8, 9}, {0x001558E6, 10, 11}};
}
