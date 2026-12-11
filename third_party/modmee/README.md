# Modmee Character Editor 0.22.8, Chiev VI build

This is the source of the Modmee Character Editor that `MaluX-Menu.exe`
installs when "Also install Modmee Character Editor" is ticked.

- Original: Modmee Character Editor 0.22.8 by Modmee,
  https://github.com/Modmee/modmee-character-editor
- Licence: GPL-3.0-or-later (see `LICENSE`). Built on research and data from
  Z-ROX: credit KLVS and Z-ROX (see `NOTICE-Z-ROX.md`, section 7(b)).
- Runs on VISE by letilav0 (MIT), https://github.com/letilav0/VISE

## Changes made for Chiev VI

Every change is marked with a `Chiev VI` comment. Nothing else differs from
Modmee's 0.22.8 source.

1. No F5 key. The Chiev VI menu opens the editor (Appearance > Character
   Editor (By Modmee)) through a small shared-memory block,
   `Local\ChievVI_Modmee`, inside the game's process only (`src/plugin.cpp`,
   `src/creator.inc`).
2. Modmee reports through that block whether it is open or in use, so Chiev
   VI's Become someone waits while Modmee is used (`src/plugin.cpp`).
3. Modmee's own "Become someone" pages are off; Chiev VI has its own and the
   two clashed (`src/plugin.cpp`).
4. The main colours changed to Chiev VI's (pink, orange, deep purple); the
   key hints say Esc instead of F5 (`src/creator.inc`).

## Building

Needs the VISE SDK headers and Visual Studio 2022:

    cmake -B build -DVISE_SDK=<path to VISE sdk include>
    cmake --build build --config Release

This gives `modmee.asi` (the loader) and `modmee_core.dll` (the editor).
`modmee.asi` goes in VISE's `plugins` folder, `modmee_core.dll` in
`plugins\modmee_core`.
