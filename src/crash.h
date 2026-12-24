// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

void InstallCrashReporter();

struct AddressSpace
{
    bool large = false;
    unsigned freeMb = 0, totalMb = 0;
};
AddressSpace GetAddressSpace();
unsigned LargestFreeMb();   // the largest free block; takes some ms: not on the game's thread
unsigned LastLargestFreeMb();   // as last looked at (every 10 s), 0: not yet; for any thread
uint32_t FrozenMs();        // how long the game's loop has stood still, while it should be running
void CheckCrashReporter();
void FreezeBeat(bool watch);
void WatchLoad(bool loading);   // a save begins to load, or is done: one that stands still for long is reported too
#ifdef NVCOOP_LAB
void LogAllThreads(const char* about);   // where every thread of the game stands
#endif
void StopFreezeWatch();     // the game is closing or leaving co-op: standing still is no freeze now
