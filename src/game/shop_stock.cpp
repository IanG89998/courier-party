// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/shop_stock.h"

#include "game/addresses.h"
#include "game/game.h"
#include "game/hook_code.h"
#include "log.h"

#include "nvse/GameObjects.h"

#include <atomic>

namespace game
{
    namespace
    {
        struct Changes { void* items; TESObjectREFR* owner; };   // the start of the game's InventoryChanges

        using RollFn = void(__thiscall*)(Changes*);
        RollFn g_roll = nullptr;
        std::atomic<int> g_filling{0};

        // Most chests are filled when their area loads, which another thread may do. An ordinary box filled in that same
        // moment gets the game's own chances too, which harms nothing.
        void __fastcall Roll(Changes* changes)
        {
            const bool shop = changes && IsShopChest(changes->owner);
            if (shop && g_filling++ == 0)
                ShopChances(true);
            g_roll(changes);
            if (shop && --g_filling == 0)
                ShopChances(false);
        }
    }

    bool InstallShopStock()
    {
        constexpr uint8_t kStart[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        return g_roll || HookStart(addr::kInitLeveledItems, kStart, sizeof(kStart), reinterpret_cast<const void*>(&Roll), g_roll);
    }
}
