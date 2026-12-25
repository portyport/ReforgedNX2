<div align="center">

# Reforged NX2

**Warcraft III: Reforged on the Nintendo Switch 2, running natively from your own copy of the game.**

</div>

This is a homebrew engine that plays Warcraft III on the Switch 2. It runs natively, not through an emulator, and loads the game files you copy over from your PC install.

It is currently built for version **3.0.1.24371** of the game.

* Reign of Chaos and The Frozen Throne in one app, with every campaign on one screen.
* All three graphics modes from the current PC version: **Classic**, **Reforged** and **Definitive Edition**.
* A controller layout made for handheld play, plus Joy-Con 2 mouse, USB mouse and keyboard.
* Campaigns, skirmish against the computer, custom maps (JASS and Lua), saving and loading.

> **Status: alpha.** On the console, the first Prologue mission plays in Reforged graphics at about 40 to 68 FPS, with the 3D picture drawn at 60% resolution. Heavier maps, such as one of the large Night Elf missions, load and play but still drop frames and stutter. Expect bugs.

## You need to own the game

**No game files are included.** You need to buy [Warcraft III: Reforged](https://warcraft3.blizzard.com/) from Blizzard and use the files from your own install. It won't run without them.

## What you need

| | |
|---|---|
| Console | A Nintendo Switch 2 that runs homebrew through [kaiHEN](https://github.com/ouncebrew/kaihen) |
| Game | Your own copy of Warcraft III: Reforged, installed on a PC. Currently built for version `3.0.1.24371` |
| SD card | About 35 GB free |
| `reforged.nro` | There is no download yet, so you [build it yourself](docs/BUILDING.md) |

## Quick start

1. **Buy and install** Warcraft III: Reforged on your PC through Battle.net, and let it finish downloading.
2. **Build** `reforged.nro` ([docs/BUILDING.md](docs/BUILDING.md)).
3. **Copy** the NRO, plus `Data` and `.build.info` from your Warcraft III folder, to the SD card:

   ```
   /switch/reforged-nx/
       reforged.nro
       game/
           .build.info
           Data/
   ```

   To copy over a USB cable, use [NS2xUSBDirect](https://github.com/blueshockz47/NS2xUSBDirect).
4. **Start it** from the Homebrew Menu (hold **R** while launching a game).

The full walkthrough and fixes for common problems are in **[docs/SETUP.md](docs/SETUP.md)**.

## Where it's at

| Working (on PC unless noted) | |
|---|---|
| Runs on a real Switch 2 | First Prologue mission played, 1080p output, Vulkan |
| Graphics | All three modes, with lighting, shadows, water, foliage, weather, effects and team colours |
| Campaigns | All nine show up, and each one leads from mission to mission to the end. A test script got through every mission, but about 4 in 10 needed their victory triggered for them, so they still need real players |
| Skirmish | Melee maps against the computer |
| Custom maps | JASS and Lua maps, including ones that build their own interface |
| Cinematics | Movies, letterboxed scenes and faces that move with the speech |
| Saves, options menu, sound | Working |

| Still to do | |
|---|---|
| Performance | A steady 60 FPS in Reforged graphics on all maps, at a higher 3D resolution. Some maps already hold 60 |
| Balance and AI | Still needs improvements in some parts of the game |
| Options menu | A few rows don't do everything they do on PC |
| Lua maps | One human player only for now |

## Out of scope

These aren't planned:

* **Battle.net.** No online play, matchmaking, ladder or account features through Blizzard's servers.
* **Forsaken Kingdom campaign.** Its maps look encrypted, and this project doesn't break protection.
* **World Editor.** You can play custom maps but not make them.

## Controls

| Button | What it does |
|---|---|
| Left stick / right stick | Move the pointer / move the camera |
| **A** / **B** | Left click (hold to drag a box) / right click (move, attack, gather) |
| **X** / **Y** | Cancel / attack |
| D-pad | Left: town hall. Up: hero. Right: last alert. Down: idle worker |
| Hold **ZL** | Top row of the command card |
| Hold **ZL + ZR** | Middle row |
| Hold **ZR** | Bottom row, and items 1 to 4 on the D-pad |
| Hold **R** + button | Control groups (hold the button to save one) |
| **L** | Shift: queue orders, add to the selection |
| **+** / **−** | Game menu / chat |

While you hold ZL, ZR or R, the button for each command is shown on screen.

## Documentation

| | |
|---|---|
| [docs/SETUP.md](docs/SETUP.md) | Installing it, folder layout, troubleshooting |
| [docs/BUILDING.md](docs/BUILDING.md) | Building the NRO and the PC version |
| [docs/CREDITS.md](docs/CREDITS.md) | Credits and licences |

## Reporting bugs

Open an issue with the map, the graphics mode, what you did, and `reforged.log` from `/switch/reforged-nx/`. Check the log for anything private first. **Please don't ask for, link to, or attach game files.**

## What this project added

* **Reforged and Definitive graphics.** The original engine only had Classic. The lighting, materials, water, plants, particle effects and facial animation were all written for this project.
* **A Vulkan renderer**, which the Switch 2 version runs on.
* **The Switch 2 port**, with its own controller layout and Joy-Con mouse support.
* **Support for game version 3.0.1.**

## Built off the backs of kings

* **[open-work-work](https://github.com/saschb2b/open-work-work)** by saschb2b and contributors. This is a fork of their engine. Most of the game logic is theirs, and so is the Classic renderer we built on.
* **[openwarcraft3](https://github.com/corepunch/openwarcraft3)** by corepunch, the engine open-work-work itself grew from.
* **[W3AndroidEngine / Warsmash Reforged](https://github.com/nikoltu/W3AndroidEngine)** by nikoltu, which carries on Retera's Warsmash. It showed how the newer Reforged formats behave. It was used as a reference only, and none of its code is in here.
* **[kaiHEN](https://github.com/ouncebrew/kaihen)**, **[libounce](https://github.com/ouncebrew/libounce)** and **[OunceVK](https://github.com/ouncebrew/ouncevk)** by ouncebrew, for Switch 2 homebrew and the Vulkan driver.
* **[devkitPro](https://devkitpro.org/)**, **libnx**, **Mesa/NVK**, **FFmpeg**, **SDL** and **Lua**.

The full list with licences is in [docs/CREDITS.md](docs/CREDITS.md).

## Legal

* This is an unofficial fan project. **It is not affiliated with, endorsed by, or sponsored by Blizzard Entertainment, Microsoft or Nintendo.**
* *Warcraft*, *Reign of Chaos*, *The Frozen Throne* and *Reforged* are trademarks of Blizzard Entertainment, Inc. The names are used only to say what this works with.
* No game files, keys, cracks or DRM bypasses are included. Blizzard's program is neither needed nor changed. You supply your own legally bought copy.
* The source is under the **MIT licence** (see [LICENSE](https://github.com/portyport/ReforgedNX2/blob/main/LICENSE)). Bundled and linked libraries keep their own licences.
* Homebrew is at your own risk. It can get a console banned from Nintendo's online services.
