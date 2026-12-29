<h1 align="center">MaluX Menu</h1>

<p align="center">
  <b>A free, open-source story-mode mod menu for GTA VI on PC</b>, run by <b>RecodeX / VODKA</b>, <b>Tequila</b>, <b>LarpCity Neo</b> or <b>larp</b>.<br>
  Five themes with animated mascots, a menu in Portuguese, English, French, Spanish, Chinese and Arabic, keyboard and controller.<br>
  You supply your own legally obtained copy of the game.
</p>

> [!NOTE]
> **MaluX Menu is a fork of [Chiev VI](https://github.com/Lechefdev/chiev-vi) by [Lechefdev](https://github.com/Lechefdev).**
> The menu, the core that loads it into the game, the installer and most options come from Chiev VI. All credit for
> that work goes to Lechefdev and the Chiev VI contributors. MaluX Menu adds its own themes, controls, pictures and
> options on top (below), and follows Chiev VI's releases.

<p align="center">
  <img alt="version" src="https://img.shields.io/badge/version-0.7.7x-purple">
  <img alt="scope" src="https://img.shields.io/badge/scope-story%20mode%20only-green">
  <a href="LICENSE"><img alt="license" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue"></a>
</p>

> [!IMPORTANT]
> **No game files here.** This repository holds no game files, code, assets or footage, only small pictures of the
> menu itself. MaluX Menu is an independent fan project, not affiliated with or endorsed by the game's publisher.
>
> **Story mode only.** The menu switches itself off in any online mode, and there is no online feature.

<p align="center">
  <a href="https://github.com/zmalux/MaluX-Menu/releases/tag/v.0.7.7x"><b>Download v.0.7.7x</b></a> ·
  <a href="#whats-new-in-v077x">What's new</a> · <a href="#themes">Themes</a>
</p>

## Themes

<p align="center"><img src="docs/images/malux-077x-themes.png" alt="Five MaluX Menu themes with animated mascots" width="920"></p>

Choose a theme in **Settings > Theme**. Each has its own animated banner, mascot, particles, colors and cursor.

| Theme | Appearance |
| --- | --- |
| **Pride** | Soft pink, violet and blue gradients, clouds, rainbow and a playful cat. |
| **Pride Night** | Dark plum and blue glass, stars, moon and the Pride mascot. |
| **MiMi** | Warm chocolate, cream and amber highlights with floating paws. |
| **Yoru** | Black ink, white paper, a red sun and drifting petals. |
| **Watch Dogs** | Black with cyan and magenta accents, city lights and an animated hooded figure. |

### New mouse window

A wide, mouse-driven interface with sidebar navigation, search, grouped settings and a visual vehicle grid. Keyboard and controller navigation remain available.

<p align="center"><img src="docs/images/malux-077x-window.png" alt="MaluX's sidebar interface across the five themes and its visual vehicle grid" width="920"></p>

### Custom cursors

<p align="center"><img src="docs/images/malux-077x-cursors.png" alt="Five custom cursor styles and their hover variants" width="800"></p>

### Clothing and item previews

Browse garments piece by piece, filter by category and color, and save outfits. Vehicle and weapon lists show preview images and real names when available.

<p align="center"><img src="docs/images/malux-077x-clothing.png" alt="Clothing categories and dress selection in the Pride theme" width="920"></p>

## What MaluX Menu adds to Chiev VI

**Look and feel**
- **Five themes** with their own colours and animated mascots drawn behind the menu: **Watch Dogs** (default: neon on
  black, a hooded figure with a breathing body, pulsing face and glitches, an animated logo in the banner, drifting
  glitch shapes), **Pride** (pink to blue, a dancing cat), **MiMi** (warm brown, a girl with floating bones),
  **Yoru** (white paper, black ink, red accent), and **Pride Night** (dark plum glass, moon and stars). The chosen theme is kept and applied from the first frame.
- The **MaluX** banner with its heart, startup notice in the theme's colours, OFF switches readable on light themes.
- **Pictures beside the outfit lists:** all 353 outfits of Lucia and Jason, shipped in the installer.
- Each **weapon row names the real gun** it looks like (Colt M1911, Desert Eagle, Glock 17, MP5, M4, AKM, Barrett M82...).
- Hundreds more texts translated, so the menu reads in Portuguese throughout.

**Controls**
- The **controller drives the menu through the game's own input** (DualSense and DualShock work without DS4Windows or
  Steam Input), and while the menu is open the game gets no pad or menu keys: your character stops walking.
- Keyboard: arrows, Enter and Backspace work in the menu; by default the whole keyboard stays in the menu while it is open.
- Faster pad repeat with catch-up when you hold a direction.

**Options**
- **Criminal profile** for Jason and Lucia (Professional to Irredeemable) with a **lock** that keeps it across starts.
- **Switch story character** between Jason and Lucia from the menu.
- **Weapons:** the old weapon is put away before the new one is drawn (the game used to drop it and leave the hand
  empty); one row per weapon name.
- **Freeze the world** and **Freeze traffic** leave the vehicles you spawned alone.
- Fix: getting into a car right after spawning it no longer crashes.

**Runs on more PCs**
- **RecodeX / VODKA** (up to v0.5.4) and **LarpCity Neo** (up to Test 6) next to larp: the installer finds them, even
  inside the folder a zip was unpacked into, and the controller gate works with RecodeX's hosted start.
- The installer ships the crash reporter, and Uninstall removes everything it installed.
- No path or name of the build PC inside the shipped files.

## What's new in v.0.7.7x

- Five themes with animated mascots and custom mouse cursors.
- Mouse-driven sidebar window, search, keyboard and controller controls.
- Vehicle, weapon and garment browsing with preview images and real names where available.
- Tequila Classic and Native support. Both modes use the same mods folder.
- Installer updates the shared core without changing saved menu settings.

The Native mode's image layout and native table have been checked offline; in-game validation is still pending.

## What's new in 0.7.0

**New menu layout.** The main menu is now ordered by how often each page is used:
**Favourites, Player, Appearance, Vehicles, Weapons, Teleport, Money, Police, Story and missions, People, Animations,
World, Settings.** Long pages were split: **Body and gym** opens from the top of Player, **Tuning** from Vehicles,
**Time and weather** and **Camera, HUD and screen** from World. **Beta test** moved into Settings.

**New options** (from Chiev VI 0.7.0, Kerosene 0.10.1, WorldSmith, larp-trainer and Palmline):
- **Money:** give cash, fill or keep the wallet full, **lock cash on hand**, **lock bank balance**.
- **Police:** **lock wanted level**, **clear police attention** even at 0 stars.
- **Story and missions:** skip, restart or quit mission stages, cutscenes, switch between Jason and Lucia,
  spawn story characters, **relationship** (0 to 100, set or lock), criminal profile for Jason and Lucia.
- **Player:** **unlimited Focus**, **refill Focus**, **unlimited stamina**, **set hunger** and **set fatigue**,
  log a bench press or treadmill set.
- **People:** play as the nearest NPC (with their clothes), become someone, bodyguards and squad orders.
- **Vehicles:** spawned cars need **no key**, **unlock** the car you're in, **refuel**, **infinite fuel**,
  **flying car** (experimental), **into the nearest train**.
- **Weapons:** **teleport gun** (shoot somewhere and you're there; shoot a car and you get in). Each weapon row shows
  the real gun it looks like.
- **World:** reveal the whole map with the game's own fog map, presets **Drive**, **Chaos** and **Calm**.
- **Pictures** of every outfit of Lucia and Jason (353) beside the outfit lists.

**Installer:** now **MaluX-Menu.exe**. It finds RecodeX, VODKA (v0.5.4) and LarpCity Neo (Test 6) even when the zip
was unpacked into a folder of its own, and **Uninstall** now also removes the pictures, languages and native table it
installed (your settings and logs stay).

**Privacy:** the menu has no network code and the shipped files contain no path or name from the PC they were built on.
The installer only goes online when you press **Check for updates**.

## Pages

| Page | What's on it |
| --- | --- |
| **Favourites** | Recently used options and your favourites, each with its own key that works without opening the menu. |
| **Player** | Invincible, heal, vitals, special ability and Focus, stamina, hunger and fatigue, movement, invisibility, emotes, super powers. **Body and gym:** muscle and weight part by part, skill ranks, gym levels. |
| **Appearance** | Outfits with pictures, wardrobe (about 10,000 items), tattoos, bags, size, undress, Modmee Character Editor. |
| **Vehicles** | Spawn any vehicle (search, favourites, police and military); the one you're in: repair, driving, stunts, lights and doors, autopilot, speedometer, fuel and keys. **Tuning:** parts, paint and neon, extras, tyre smoke. |
| **Weapons** | Weapons by type with their real names, ammo, gun modes (teleport gun, gravity gun and more). |
| **Teleport** | Waypoint, places, saved positions, steps, no-clip, freecam, nearest train. |
| **Money** | Wallet and bank: give, fill, keep full, lock. |
| **Police** | Never wanted, set, clear or lock the wanted level, six stars, police ignore you, ghost mode. |
| **Story and missions** | Mission stages, cutscenes, Jason and Lucia, story characters, relationship, criminal profile. |
| **People** | Become someone, play as the nearest NPC, people around you, bodyguards and squad. |
| **Animations** | 1,424 animations by group, with search, on you or the people near you. |
| **World** | Traffic and people, nearby vehicles, map, water, physics, scenery. **Time and weather:** clock, game speed, every weather, sky. **Camera, HUD and screen:** first person, HUD, ESP and radar, screen and sound, presets, logging. |
| **Settings** | Language, menu size, theme, keyboard and controller, experimental options, Beta test, Plugins. |

Options not yet confirmed in the game are marked **EXP** and stay hidden unless Settings > Show experimental options is on.

## What you need

- **Windows 10 or 11, 64-bit.**
- **Your own legally obtained copy of the title**, the Xbox Series build 1.0.2.1, run on PC by
  **[larp](https://github.com/larpcity/larp) 1.1.8 or newer** (tested on 1.1.8 to 1.3.0).
  The ready-made `larp.exe` works: no patch, no building.
  **[VODKA](https://github.com/skuza-oss/vodka)** or RecodeX (`vodka.exe` / `RecodeX.exe`, v0.5.x) and
  **[LarpCity Neo](https://github.com/larpcity/larpcity-neo)** (`LarpNeo\bin\larp.exe`) work too: they load mods
  from a `mods` folder the same way.
- **Tequila**: Classic and Native renderer modes use the same `mods` folder. Native mode has been checked offline, with in-game testing pending.
- **A keyboard, mouse or controller.**

Older larp or VIctory: see [Other layers](#other-layers-older-larp-victory).

## Install

For this update, download the new installer directly rather than relying on the updater in older releases.

> [!TIP]
> **Two clicks.** Download **`MaluX-Menu.exe`** from the [latest release](../../releases/latest), close the
> game, run it, pick your game folder and your Tequila, larp, VODKA or LarpNeo folder, press **Install**. Then start your compatibility layer the way you always
> do, load your story save and press **F4**.

The installer has the menu built in. It downloads nothing and sends nothing anywhere. It checks your
Windows, DirectX and game version first, and its **Check** button tells you what is wrong if the menu doesn't open.
Windows may show "Windows protected your PC" because the file isn't signed: click **More info**, then **Run anyway**
(or build it yourself, below).

**By hand**, if you prefer. `<game>` is the folder with `game_scarlett_master.exe` in it:

```
<Larp>\mods\shvi_core.dll           (or <Larp>\bin\mods, or %LOCALAPPDATA%\larp\mods)
<VODKA>\mods\shvi_core.dll          (VODKA: the folder with vodka.exe; it reads no other mods folder)
<LarpNeo>\mods\shvi_core.dll        (LarpCity Neo: or LarpNeo\bin\mods, or %LOCALAPPDATA%\larp-neo\mods)
<Tequila>\mods\shvi_core.dll        (Classic and Native)
<game>\shvi\shvi_core.dll
<game>\shvi\plugins\trainer.asi
<game>\shvi\natives\1794606036.json
<game>\shvi\lang\                   fr.txt, es.txt, pt.txt, zh.txt, ar.txt
```

Never put `trainer.asi` in larp's `mods` folder: only `shvi_core.dll` goes there.

**How it works:** larp loads every DLL in its `mods` folder before the game starts. Chiev VI's core waits there
for larp to load the game, then starts the menu from `<game>\shvi`. Your game files are never changed.

**Check it loaded:** `<game>\shvi\shvi.log` says `hosted start` and then `trainer: started, F4 opens the menu`.
On larp, **F10** is larp's own menu and **F9** its FPS overlay: use the numpad for Chiev VI.

**Uninstall:** run `MaluX-Menu.exe` and press **Uninstall** . Your settings and
logs stay in `<game>\shvi`.

### Other layers (older larp, VIctory)

- **larp older than 1.1.8:** build it with [`hosts/larp/shvi-loader.patch`](hosts/larp) and start it with
  `SHVI_LOAD_DLLS=<game>\shvi\shvi_core.dll`. Better: update larp.
- **VIctory:** apply [`hosts/victory/load_host_dlls.patch`](hosts/victory), which adds `VICTORY_LOAD_DLLS`.

With `SHVI_LOAD_DLLS` (or `LARP_LOAD_DLLS`) set, the mods-folder copy stays off, so the two
ways never start twice. Use one or the other.

## Controls

| Key | Does |
| --- | --- |
| **F4** | Open and close the menu (on a laptop, often **Fn + F4**) |
| **Numpad 8 / 2** | Up and down |
| **Numpad 4 / 6** | Change a value |
| **Numpad 5** | Select |
| **Numpad 0** | Back |
| **Right** on a vehicle | Add it to favourites, or remove it |
| **Controller** | RB + D-pad left opens it; D-pad moves, A selects, B goes back |

When the game has loaded, a line at the bottom left says **"MaluX is running"** for 12 seconds. If you never see
it, Chiev VI did not load: run the installer's **Check**.

**Another key to open the menu:** add a line `menu_key Insert` to `<game>\shvi\trainer_settings.txt` (F4 keeps
working). Allowed: F1, F2, F3, F6, F7, F11, F12, Insert, Home, End, PageUp, PageDown, Pause. Not F5, F8, F9 or F10:
larp uses them.

## Build

You need Visual Studio 2022 or 2026 (MSVC), CMake 3.24 or later and Python 3.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

The installer is built too: `build\tools\installer\setup\Release\MaluX-Menu.exe`, with the core, the menu,
the native table and the languages of that build inside it.

The menu's code is in [`samples/trainer/`](samples/trainer). Translations are one table,
[`samples/trainer/lang/translations.txt`](samples/trainer/lang/translations.txt): one line per text, in all six
languages.

## Known bugs

- **Most 0.7.0 options are new** and not tested much in the game yet: tell what works and what doesn't.
- **Relationship** writes game memory on the Xbox Series 1.0.2.1 build only; on other builds it says so and changes nothing.
- **Give every weapon** may give only some of them: the game holds a limited number. Use **Empty my weapon slots** first.
- **Become someone:** becoming a story character can freeze the game, and going back from an animal can close it. Save first.
- **Cash and bank:** the amount on screen only updates after your next purchase.
- **Title updates** can move what the menu relies on. Wait for an update here after a title update.

Found another one? [Open an issue](../../issues/new). Say which option, what you expected and what happened,
and attach `<game>\shvi\shvi.log` from that run. Never attach game files, saves, screenshots or recordings.

## Contributing

Pull requests are welcome: fixes, new options, translations. Read [CONTRIBUTING.md](CONTRIBUTING.md) and the
[asset policy](docs/asset-policy.md) first. For translations, fix or add a line in `translations.txt`, and run the tests.

## Credits and license

- [Chiev VI](https://github.com/Lechefdev/chiev-vi) by Lechefdev: the menu this one is built from.
- WorldSmith Trainer VI (flying car, teleport gun, nearest train), [larp-trainer](https://github.com/Yoshi-233/larp-trainer) (hunger, fatigue, gym sets, police attention, stamina) and [Palmline](https://github.com/Raxu14/palmline) (presets), all GPL-3.0.

- [ScriptHook VI](https://github.com/modpapi/scripthook-vi): the hook, the SDK and the trainer this menu is built on.
- [FRO Trainer](https://github.com/fraustiz/fro-trainer): where ScriptHook VI's trainer started, and most of v0.4's new options.
- [Menyoo DX12](https://github.com/joeplenty) (via FRO Trainer): the wardrobe, tattoo, bag and place catalogues.
- [Kerosene](https://github.com/ACDevkit/Kerosene) (MIT): becoming another person, the 1,424 animations, the car spawner,
  first person, snow, clothes in place, police car versions and the full weather list.
- [first-person-native](https://github.com/ChuangHoward902/first-person-native) (MIT): the first-person camera findings Kerosene builds on.
- [Menyoo](https://github.com/MAFINS/MenyooSP): ideas only for newer options (no code taken).
- [Modmee Character Editor](https://github.com/Modmee/modmee-character-editor) by Modmee (GPL-3.0-or-later): installed and opened from
  Chiev VI's Plugins page. Built on research and data from Z-ROX: credit **KLVS and Z-ROX**. Body slider names from SixNG
  (holdmysocks) / OpenVI (TheoBIET). It runs on [VISE](https://github.com/letilav0/VISE) by letilav0 (MIT).
- gta6-mod-sdk, ViceX / Draco7z, gta6master and ViceHook: engine findings, credited in [NOTICE](NOTICE).
- [larp](https://github.com/larpcity/larp) and VIctory: the layers that run the game on PC.

MaluX Menu is a fork of [Chiev VI](https://github.com/Lechefdev/chiev-vi) by Lechefdev. It is free software under the **GNU General Public License v3.0 or later**, like Chiev VI and ScriptHook VI.
See [LICENSE](LICENSE). What comes from which project: [NOTICE](NOTICE). Security issues: [SECURITY.md](SECURITY.md).

