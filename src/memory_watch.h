// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/far_area.h"

// How much address space our game has left, looked at once a second by a thread of its own: going through all of it
// takes tens of ms, too long for a frame. The first call starts the thread and gives no figures yet (known false).
coop::FarMemory WatchMemory();
