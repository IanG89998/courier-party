// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

namespace display
{
    void Install();
    void Update();
    // Puts ours in the game's import table for a DLL's function. Null: the game doesn't have it there (another mod's?)
    void* PatchImport(const char* dll, const char* function, void* replacement, void** original = nullptr);
}
