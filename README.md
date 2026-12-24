<div align="center">

# Reforged NX2

**Warcraft III: Reforged on the Nintendo Switch 2, running natively from your own copy of the game.**

</div>

This is a homebrew engine that plays Warcraft III on the Switch 2. It isn't an emulator or a wrapper around the PC program. It is a separate engine, built for the console, that reads the files of a PC install you copy to the SD card.

* Reign of Chaos and The Frozen Throne in one app, with every campaign on one screen.
* All three graphics modes from the current PC version: **Classic**, **Reforged** and **Definitive Edition**.
* A controller layout made for handheld play, plus Joy-Con 2 mouse, USB mouse and keyboard.
* Campaigns, skirmish against the computer, custom maps (JASS and Lua), saving and loading.

> **Status: alpha.** The first console build started, loaded the first Prologue mission in Reforged graphics and ran at about 44 to 48 FPS. A lot has been added and sped up since, but that newer code has only been tested on a PC so far. Expect bugs, and don't expect a locked 60 yet.

## You need to own the game

**There are no game files here and there never will be.** You need to buy [Warcraft III: Reforged](https://warcraft3.blizzard.com/) from Blizzard and use the files from your own install. Without them the app only shows a message telling you what is missing.

## What you need

| | |
|---|---|
| Console | A Nintendo Switch 2 that runs homebrew through [kaiHEN](https://github.com/ouncebrew/kaihen) |
| Game | Your own copy of Warcraft III: Reforged, installed on a PC. Tested with version `3.0.1.24371` |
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
4. **Start it** from the Homebrew Menu (hold **R** while launching a game).

The full walkthrough and fixes for common problems are in **[docs/SETUP.md](docs/SETUP.md)**.

## Where it's at

| Working (on PC unless noted) | |
|---|---|
| Boots and draws on a real Switch 2 | Early build, 1080p output, Vulkan |
| Graphics | All three modes, with lighting, shadows, water, foliage, weather, effects and team colours |
| Campaigns | All nine show up, and each one leads from mission to mission to the end. A test script got through every mission, but about 4 in 10 needed their victory triggered for them, so they still need real players |
| Skirmish | Melee maps against the computer |
| Custom maps | JASS and Lua maps, including ones that build their own interface |
| Cinematics | Movies, letterboxed scenes and faces that move with the speech |
| Saves, options menu, sound | Working |

| Still to do | |
|---|---|
| Testing on the console | The big one: long sessions, memory use, sleep and resume, docked and handheld |
| Performance | A steady 60 FPS in Reforged graphics |
| Balance and AI | Not yet compared closely with the PC game |
| Options menu | A few rows don't do everything they do on PC |
| Lua maps | One human player only for now |
| Script functions | 27 rarely used ones are missing |
| Forsaken Kingdom campaign | **Not planned.** Its maps look encrypted, and this project doesn't break protection |
| Battle.net | **Not planned.** No online play through Blizzard's servers |

## Controls

Think of it as a mouse and keyboard under your thumbs.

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

While you hold ZL, ZR or R, the buttons show up on the command card, so there is nothing to memorise.

## Documentation

| | |
|---|---|
| [docs/SETUP.md](docs/SETUP.md) | Installing it, folder layout, troubleshooting |
| [docs/BUILDING.md](docs/BUILDING.md) | Building the NRO and the PC version |
| [docs/CREDITS.md](docs/CREDITS.md) | Credits and licences |

## Reporting bugs

Open an issue with the map, the graphics mode, what you did, and `reforged.log` from `/switch/reforged-nx/`. Have a quick look through the log first and cut anything you don't want public. **Please don't ask for, link to, or attach game files.**

## Built off the backs of kings

Almost none of this would exist without the people who did the hard parts first:

* **[open-work-work](https://github.com/saschb2b/open-work-work)** by saschb2b and contributors. This is a fork of their engine, and most of the game logic here is theirs. If you want Warcraft III on Linux, Windows, Android or a Steam Deck, go there.
* **[openwarcraft3](https://github.com/corepunch/openwarcraft3)** by corepunch, the engine open-work-work itself grew from.
* **[W3AndroidEngine / Warsmash Reforged](https://github.com/nikoltu/W3AndroidEngine)** by nikoltu, which carries on Retera's Warsmash. It showed how the newer Reforged formats behave. It was used as a reference only, and none of its code is in here.
* **[kaiHEN](https://github.com/ouncebrew/kaihen)**, **[libounce](https://github.com/ouncebrew/libounce)** and **[OunceVK](https://github.com/ouncebrew/ouncevk)** by the ouncebrew folks. Without them there is no Switch 2 homebrew, and no Vulkan on it.
* **[devkitPro](https://devkitpro.org/)**, **libnx**, **Mesa/NVK**, **FFmpeg**, **SDL** and **Lua**.
* **[TheOrangeBoxNX2](https://github.com/Bryce4643/TheOrangeBoxNX2)**, which this README takes its layout from.
* **Blizzard Entertainment**, for Warcraft III.

The full list with licences is in [docs/CREDITS.md](docs/CREDITS.md).

## Legal

* This is an unofficial fan project. **It is not affiliated with, endorsed by, or sponsored by Blizzard Entertainment, Microsoft or Nintendo.**
* *Warcraft*, *Reign of Chaos*, *The Frozen Throne* and *Reforged* are trademarks of Blizzard Entertainment, Inc. The names are used only to say what this works with.
* No game files, keys, cracks or DRM bypasses are included. Blizzard's program is neither needed nor changed. You supply your own legally bought copy.
* The source is under the **MIT licence** (see [LICENSE](LICENSE)). Bundled and linked libraries keep their own licences.
* Homebrew is at your own risk. It can get a console banned from Nintendo's online services.
