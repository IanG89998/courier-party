// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace game
{
    // Co-op balanced makes the level lists of boxes give half as often, list within list. A merchant's guns come
    // from a list in a list in a list, so shops had few of them left. While a merchant's chest is filled the lists
    // now have the game's own chances, but for ammo, food and medicine.
    bool InstallShopStock();
}
