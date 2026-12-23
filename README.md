# Courier Party

A co-op multiplayer mod for Fallout: New Vegas (Steam), **based on [New Vegas Co-op](https://github.com/Zyrcxies/NewVegasCoop) by
Zyrcxies** (0.1.13). This is a modified version, not the official New Vegas Co-op; please don't report its bugs to
the original's author.

Source code: https://github.com/IanG89998/courier-party (the same licence as the original).

What is changed: the host's game decides as much as it can (XP, karma, kills, reputation, doors, locks, terminals,
quest commands, dialogue results, dropped items), and a friend's game shows the result and sends that player's
actions. It also fixes crashes: areas around far friends, loading saves, reviving NPCs, startup, a patrol point
switched off; and NPCs from levelled lists keep their own name and faction in a friend's game. Both players need this
version: it refuses a game on another protocol version.

The files keep the original's names (`NVCoop.dll`, `NVCoop.ini`, `MCM/NVCoop.json`), so settings carry over and
the original can be put back in its place. Don't install both at once.

## Requirements
- Fallout: New Vegas on Steam, with [xNVSE](https://github.com/xNVSE/NVSE/releases)
- To build: Visual Studio Community 2026 with "Desktop development with C++", and Git

## Building
1. Clone with the xNVSE code included: `git clone --recursive https://github.com/IanG89998/courier-party.git`
   (already cloned? run `git submodule update --init`)
2. Optional, to copy the plugin into your game after each build: copy this into a new file `CMakeUserPresets.json` (it's personal, not committed) and set your game folder:
   ```json
   { "version": 6,
     "configurePresets": [{ "name": "local", "inherits": "x86",
       "cacheVariables": { "GAME_DIR": "C:/Path/To/Fallout New Vegas" } }],
     "buildPresets": [{ "name": "local-debug", "configurePreset": "local", "configuration": "Debug" }] }
   ```
3. Open the folder in Visual Studio (File → Open → Folder) and pick the preset, or from a terminal:
   `cmake --preset local` then `cmake --build --preset local-debug`
4. Start the game with `nvse_loader.exe`. The plugin writes `NVCoop.log` in the game folder.

## Credits
Based on [New Vegas Co-op](https://github.com/Zyrcxies/NewVegasCoop) by Zyrcxies: most of this code is theirs.
The two-game test hooks (`src/dev/focus_input`, `test_documents`, `test_mute`, `test_window`) are taken from
[Sufficingpit29's fork](https://github.com/Sufficingpit29/NewVegasCoop) (branch `pr7-lab`), the revive guards in
`src/coop/copy_revive.h` from their pull request #12 to the original, the shared body poses
(`src/game/body_sync`, `ragdoll`, `havok`) from their pull request #10, and the hook that
keeps an enemy on one target (`KeepTarget` in `src/game/game.cpp`); thanks to them.
How a new line of a conversation is told from the last one (`src/game/dialogue.cpp`) is from
[joschi127's fork](https://github.com/joschi127/FNVVR-Coop-Compat). Not moving an item that is already gone, and
forgetting item moves on a load, come from [LoAlCo's fork](https://github.com/LoAlCo/NewVegasCoop).
Fixes taken from other forks of the original, with thanks: doors to another area
([LoAlCo](https://github.com/LoAlCo/NewVegasCoop), `9f06e2a`) and loot in another condition (`1d4f8f5`), objects animated all the time
([joschi127](https://github.com/joschi127/FNVVR-Coop-Compat), `b719ec0`), and three crash guards in
`src/game/engine_guards.cpp` ([Sufficingpit29](https://github.com/Sufficingpit29/NewVegasCoop), `bef2f0b`).
Switching off an NPC that has an enable parent (`src/coop/kept_off.h`, `797b9ea`) and telling NPCs made while playing
here from the host's (`WhoRuns` in `src/coop/holds.h`, `44b548c`) are by
[LoAlCo](https://github.com/LoAlCo/NewVegasCoop).
Keeping textures in video memory only (`src/video_textures.cpp`) is an idea from New Vegas Tick Fix by carxt; the code is
our own.

The original's credits:
Built on [xNVSE](https://github.com/xNVSE/NVSE). Facts about the game's memory and functions were learned from the
source of [JIP LN NVSE](https://github.com/jazzisparis/JIP-LN-NVSE), JohnnyGuitar NVSE, kNVSE, ShowOff NVSE and
Real Time Menus, and from reverse engineering with Ghidra; thanks to their authors. A big thank you also to the
[FNV decompilation](https://fnvdecomp.com) project ([source](https://github.com/momusdigital/fnv_decomp)) and its
community of contributors, who rebuilt the game function by function: it let us check how the game really works.
AI (Claude) was used as a coding assistant. No game code is included.

## License
See [LICENSE](LICENSE). In short: use it and change it however you like; don't reupload the original; you may share
a meaningfully changed version (or a project using its code) if you credit this project, say it's modified and not
the official mod, include the license, and publish its full source code under this same license.

**Reusing or rewriting this code?** You're welcome to use the ideas and features. If you copy, port or rewrite the
code itself, by hand or with an AI tool, the [license](LICENSE) asks you to credit it as "based on New Vegas Co-op by
Zyrcxies", keep the license notices and use the same license.
