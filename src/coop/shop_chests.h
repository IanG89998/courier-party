// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstddef>
#include <cstdint>

namespace coop
{
    // The chests merchants sell from, by base form without the load order's byte: every container a merchant is linked to
    // that holds level lists, the chests Gun Runners' Arsenal moves into those, and the Sink's.
    struct ShopChests { const char* file; const uint32_t* bases; size_t count; };
    namespace shop
    {
        constexpr uint32_t kGame[] = {
            0x0842D5, 0x08D21E, 0x0A23D7, 0x0CE88A, 0x0D6F50, 0x0E3412, 0x0E5F32, 0x0E605E, 0x0E666D, 0x0E8EBB, 0x0ED4D0,
            0x0EFB50, 0x0EFB54, 0x0F0B36, 0x0F3798, 0x0F9899, 0x0FAB0C, 0x0FD56C, 0x104C7B, 0x104DF4, 0x105966, 0x113212,
            0x113213, 0x115EB6, 0x11A29F, 0x11C6A0, 0x11FC4B, 0x122B4D, 0x123C95, 0x1249CF, 0x124B08, 0x1264FA, 0x128FF3,
            0x129388, 0x12938A, 0x12954D, 0x1466F2, 0x146CBE, 0x146F19, 0x14CCDC, 0x151F0D, 0x1522CE, 0x156114, 0x1584D0,
            0x1584D3, 0x158A1C, 0x15C54B, 0x15ECA8, 0x15F0C5, 0x167AC9, 0x167ACA, 0x167ACB, 0x167ACC, 0x167ACD, 0x167C59,
            0x16A229, 0x1731B8, 0x1731B9, 0x1731BA, 0x177BEE};
        constexpr uint32_t kDeadMoney[] = {0x0127B0};
        constexpr uint32_t kHonestHearts[] = {0x00DDA7, 0x010C72};
        constexpr uint32_t kOldWorldBlues[] = {0x00E30E};
        constexpr uint32_t kLonesomeRoad[] = {0x00AB4C};
        constexpr uint32_t kArsenal[] = {0x000977, 0x000978, 0x00097A, 0x00097B, 0x00097C, 0x00097E, 0x00097F, 0x000980,
            0x000981, 0x000982, 0x000983, 0x000AB0};
    }
    constexpr ShopChests kShopChests[] = {
        {"FalloutNV.esm", shop::kGame, sizeof(shop::kGame) / 4},
        {"DeadMoney.esm", shop::kDeadMoney, sizeof(shop::kDeadMoney) / 4},
        {"HonestHearts.esm", shop::kHonestHearts, sizeof(shop::kHonestHearts) / 4},
        {"OldWorldBlues.esm", shop::kOldWorldBlues, sizeof(shop::kOldWorldBlues) / 4},
        {"LonesomeRoad.esm", shop::kLonesomeRoad, sizeof(shop::kLonesomeRoad) / 4},
        {"GunRunnersArsenal.esm", shop::kArsenal, sizeof(shop::kArsenal) / 4}};

    // what a level list gives, all the lists in it counted
    enum Goods : int { kSupplies = 1, kGear = 2 };   // ammo, food and medicine; weapons, armour and weapon mods
    // Ammo and medicine stay scarce in shops, with the odd things sold among them. The rest is the game's own stock.
    constexpr bool ScarceInShops(int goods) { return goods == kSupplies; }
}
