<p align="center"><img src="docs/chiev-vi-logo-dark.png" alt="Chiev VI mod menu" width="420"></p>

<h1 align="center">Chiev VI</h1>

<p align="center">
  <b>A free, open-source story-mode trainer (mod menu) for <a href="https://github.com/modpapi/scripthook-vi">ScriptHook VI</a>.</b><br>
  For an Xbox Series title run on Windows by larp 1.1.8 or newer (tested up to 1.3.0), VODKA or LarpCity Neo. You supply your own legally obtained copy of the title.
  Keyboard (numpad) and controller. Menu in English, French, Spanish, Portuguese, Chinese and Arabic.
</p>

<p align="center">
  <img alt="status" src="https://img.shields.io/badge/status-v0.6.0%20early%20access-orange">
  <img alt="scope" src="https://img.shields.io/badge/scope-story%20mode%20only-green">
  <a href="LICENSE"><img alt="license" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue"></a>
  <img alt="PRs welcome" src="https://img.shields.io/badge/PRs-welcome-brightgreen">
</p>

> [!IMPORTANT]
> **Rule #1: nothing from any game is ever stored in this repository** ([docs/asset-policy.md](docs/asset-policy.md)):
> no game files, code, assets, screenshots or footage. You supply your own legally obtained copy of the title,
> and we don't say where to get one. Chiev VI is an independent fan project, not affiliated with or endorsed
> by the title's publisher, any platform holder or any other company. Every trademark belongs to its owner.
>
> **Story mode only.** ScriptHook VI switches every plugin off in any online mode, and we will not help
> with online use.

## Contents

- [What it does](#what-it-does)
- [What you need](#what-you-need)
- [Install](#install)
- [Controls](#controls)
- [Build](#build)
- [Known bugs](#known-bugs)
- [Contributing](#contributing)
- [Credits and license](#credits-and-license)

## What it does

| Page | What's on it |
| --- | --- |
| **Spawn vehicle** | Every vehicle in the game: all vehicles, cars by class (super, sports, muscle, classics, SUVs, vans, emergency, military…), by type, with search and favourites. A spawned vehicle lands on its wheels and is yours: not stolen, no tracker. |
| **Weapons** | Weapons sorted by type (pistols, SMGs, rifles, shotguns, snipers, heavy, launchers, thrown, melee…), given straight to your hands and loaded. Give every weapon, empty your weapon slots, refill or keep all ammo full, raise one ammo type. |
| **Player** | Invincible, heal, keep vitals full, no ragdoll; special ability charge and keep charged; infinite stamina and breath; move rate, jump, freeze, no collision, invisible; cash and bank; emotes, handcuffs; super punch, launch; fun guns (gravity gun and more), bullet time. |
| **Police** | Never wanted, clear, set or max wanted level, six stars, police ignore you, ghost mode, criminal record lock. |
| **Appearance** | Read, save and wear outfits; collect outfits of the story characters; wardrobe (about 10,000 clothing items), tattoos, bags, undress. |
| **Body and gym** | Skill ranks, gym levels and body shape. |
| **Vehicle** | Repair, auto repair, indestructible, wash; engine power, top speed, boost, burnout, set on wheels; tyres; lights; doors and locks; tuning (max upgrade), siren, neon and lights, gravity, stunts, autopilot. |
| **Teleport** | Map waypoint, places, saved positions, coordinates, steps, no-clip. |
| **Time and weather** | Hour and minute, presets, freeze clock, game speed up to x2, follow the PC clock; all 166 weather types, keep the weather, rain, snow, lightning and wind. |
| **World** | Traffic and pedestrian density; no random police, trains or boats; clear area (mission people spared); nearby people and vehicles; explosions; sea level; night and thermal vision. The Misc page has the game's own first-person view. |
| **Settings** | Language, menu size, keyboard handling, status line. |
| **Beta test** | New options not confirmed in the game yet: police and service versions of cars, undress where you stand, become any person (and go back), 1,424 animations (on you, the nearest person or everyone nearby), spawn people, control the nearest person (freeze, hands up, attack you, launch), riot, freeze traffic, ghost mode, speedometer, undo teleport, save and load your weapons. |

Each page has a small icon in the main menu. Options not yet confirmed in the game are marked **EXP** and may do nothing. Every option shows its
result at the bottom left of the screen.

## What you need

- **Windows 10 or 11, 64-bit.**
- **Your own legally obtained copy of the title**, the Xbox Series build 1.0.2.1, run on PC by
  **[larp](https://github.com/larpcity/larp) 1.1.8 or newer** (tested on 1.1.8 to 1.3.0).
  The ready-made `larp.exe` works: no patch, no building.
  **[VODKA](https://github.com/skuza-oss/vodka)** (`vodka.exe`, tested with v0.4.15) and
  **[LarpCity Neo](https://github.com/larpcity/larpcity-neo)** (`LarpNeo\bin\larp.exe`) work too: they load mods
  from a `mods` folder the same way.
- **A keyboard with a numpad, or a controller.**

Older larp or VIctory: see [Other layers](#other-layers-older-larp-victory).

## Install

> [!TIP]
> **Two clicks.** Download **`Chiev-VI-Setup.exe`** from the [latest release](../../releases/latest), close the
> game, run it, pick your game folder and your larp, VODKA or LarpNeo folder, press **Install**. Then start larp the way you always
> do, load your story save and press **F4**.

The installer has the Chiev VI files built in. It downloads nothing and sends nothing anywhere. It checks your
Windows, DirectX and game version first, and its **Check** button tells you what is wrong if the menu doesn't open.
Windows may show "Windows protected your PC" because the file isn't signed: click **More info**, then **Run anyway**
(or build it yourself, below).

**Rather use the zip?** Unzip `Chiev-VI-v0.6.0.zip` and double-click `Install-Chiev-VI.cmd`. It finds your game
folder on its own and does the same thing. `Install-Chiev-VI.cmd check` says what is installed, and
`Uninstall-Chiev-VI.cmd` takes it out again.

**By hand**, if you prefer. `<game>` is the folder with `game_scarlett_master.exe` in it:

```
<Larp>\mods\shvi_core.dll           (or <Larp>\bin\mods, or %LOCALAPPDATA%\larp\mods)
<VODKA>\mods\shvi_core.dll          (VODKA: the folder with vodka.exe; it reads no other mods folder)
<LarpNeo>\mods\shvi_core.dll        (LarpCity Neo: or LarpNeo\bin\mods, or %LOCALAPPDATA%\larp-neo\mods)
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

**Uninstall:** run `Chiev-VI-Setup.exe` and press **Uninstall** (or `Uninstall-Chiev-VI.cmd`). Your settings and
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

When the game has loaded, a line at the bottom left says **"Chiev VI is running"** for 12 seconds. If you never see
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

The installer is built too: `build\tools\installer\setup\Release\Chiev-VI-Setup.exe`, with the core, the menu,
the native table and the languages of that build inside it.

The menu's code is in [`samples/trainer/`](samples/trainer). Translations are one table,
[`samples/trainer/lang/translations.txt`](samples/trainer/lang/translations.txt): one line per text, in all six
languages.

## Known bugs

- **Give every weapon** may give only some of them: the game holds a limited number of weapons. Use
  **Empty my weapon slots** first.
- **A big vehicle** (truck, plane) spawned while you are on foot can land on you. It now appears further
  away, but stay clear.
- **Reveal the whole map** is not confirmed to do anything yet.
- **The Spawn page** (bodyguards, squads, zombie horde, survival waves) doesn't show up in the menu yet.
- **Second character options** need that point of the story.
- **Title updates** can move what the menu relies on. Wait for an update here after a title update.
- The menu banner still reads "CHIEF VI".
- **Beta test** options are new and not confirmed yet: tell us what happens.
- **Become someone:** story characters and animals are open for testing, but in our tests becoming a copy of a
  story character froze the game, and going back from an animal closed it. Save first. Go back to your story
  character before picking someone else. The person you were can't be deleted: it is hidden under the ground.
- **Cash and bank:** the money is added, but the amount on screen only updates after your next purchase.
- **Spawning a person** can take a few seconds: the game only allows it at certain moments.
- **Vehicle spawner:** the new way (from Kerosene) is refused by the game for now, so the menu uses the old one
  after a short try. Vehicles still spawn.

Found another one? [Open an issue](../../issues/new). Say which option, what you expected and what happened,
and attach `<game>\shvi\shvi.log` from that run. Never attach game files, saves, screenshots or recordings.

## Contributing

Pull requests are welcome: fixes, new options, translations. Read [CONTRIBUTING.md](CONTRIBUTING.md) and the
[asset policy](docs/asset-policy.md) first. For translations, fix or add a line in `translations.txt`, and run the tests.

## Credits and license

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

Chiev VI is free software under the **GNU General Public License v3.0 or later**, like ScriptHook VI.
See [LICENSE](LICENSE). What comes from which project: [NOTICE](NOTICE). Security issues: [SECURITY.md](SECURITY.md).

