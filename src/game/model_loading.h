// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <string>

class TESObjectREFR;

namespace game
{
    // whether what an NPC or body holds and wears has to stay as it is for now: it is on an open screen, or its model is
    // being loaded, and a thread of the game's is dressing it. Ask it before changing that, and change it later
    bool GearBusy(TESObjectREFR* ref);
    // only the second: its model is on the way. Never for our own player, whom the game loads on its main thread
    bool ModelLoads(TESObjectREFR* ref);
#ifdef NVCOOP_LAB
    void LabGearWait(bool on);     // off: as before, a model on the way isn't asked about
    void LabWeaponSlow(int ms);    // the game's thread waits so long while it puts an NPC's weapon on
    std::string LabGear();
#endif
}
