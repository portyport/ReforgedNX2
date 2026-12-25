<div align="center">

# Reforged NX2

**Warcraft III: Reforged on the Nintendo Switch 2, running natively from your own copy of the game.**

</div>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/home.jpg"><img src="docs/images/home.jpg" alt="Home screen"></a><br>Home screen</td>
<td align="center" width="50%"><a href="docs/images/campaigns.jpg"><img src="docs/images/campaigns.jpg" alt="Campaign list"></a><br>Campaign list</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/orc.jpg"><img src="docs/images/orc.jpg" alt="Orc campaign"></a><br>Orc campaign</td>
<td align="center" width="50%"><a href="docs/images/night-elf.jpg"><img src="docs/images/night-elf.jpg" alt="Night Elf campaign"></a><br>Night Elf campaign</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/human.jpg"><img src="docs/images/human.jpg" alt="Human campaign"></a><br>Human campaign</td>
<td align="center" width="50%"><a href="docs/images/prologue.jpg"><img src="docs/images/prologue.jpg" alt="Prologue campaign"></a><br>Prologue campaign</td>
</tr>
</table>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/settings-video.jpg"><img src="docs/images/settings-video.jpg" alt="Video settings"></a><br>Video settings</td>
<td align="center" width="50%"><a href="docs/images/settings-quality-1.jpg"><img src="docs/images/settings-quality-1.jpg" alt="Image quality, page 1"></a><br>Image quality, page 1</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/settings-quality-2.jpg"><img src="docs/images/settings-quality-2.jpg" alt="Image quality, page 2"></a><br>Image quality, page 2</td>
<td align="center" width="50%"><a href="docs/images/settings-quality-3.jpg"><img src="docs/images/settings-quality-3.jpg" alt="Image quality, page 3"></a><br>Image quality, page 3</td>
</tr>
</table>

This is a homebrew engine that plays Warcraft III on the Switch 2. It runs natively, not through an emulator, and loads the game files you copy over from your PC install.

It is currently built for version **3.0.1.24371** of the game.

* Reign of Chaos and The Frozen Throne in one app, with every campaign on one screen.
* All three graphics modes from the current PC version: **Classic**, **Reforged** and **Definitive Edition**.
* Five graphics presets, from 120 FPS to best looking, or set everything yourself.
* A controller layout made for handheld play, plus Joy-Con 2 mouse, USB mouse and keyboard.
* Campaigns, skirmish against the computer, custom maps (JASS and Lua), saving and loading.

> **Status: beta.** It runs well and you can play it now. Expect some bugs.

## You need to own the game

**No game files are included.** You need to buy [Warcraft III: Reforged](https://warcraft3.blizzard.com/) from Blizzard and use the files from your own install. It won't run without them.

## What you need

| | |
|---|---|
| Console | A Nintendo Switch 2 that runs homebrew through [kaiHEN](https://github.com/ouncebrew/kaihen) |
| Game | Your own copy of Warcraft III: Reforged, installed on a PC. Currently built for version `3.0.1.24371` |
| SD card | About 35 GB free |
| `reforged.nro` | [Download it](https://github.com/portyport/ReforgedNX2/releases/latest), or [build it yourself](docs/BUILDING.md) |

## Quick start

1. **Buy and install** Warcraft III: Reforged on your PC through Battle.net, and let it finish downloading.
2. **Download** `reforged.nro` from the [latest release](https://github.com/portyport/ReforgedNX2/releases/latest).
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

## Graphics presets

Pick one under Options, Video. These numbers are from playing campaign missions on a Switch 2 in handheld, in Reforged graphics, once the map had started.

| Preset | Frame limit | How it ran |
|---|---|---|
| **Speed** | 120 | 83 to 120 FPS. The 3D view drops to half size, so it looks softer |
| **Performance** | 60 | 59 to 60 FPS |
| **Balanced** | 60 | 55 to 60 FPS, a bit less in the biggest fights |
| **Quality** | 60 | 30 to 54 FPS. The 3D view is always full size |
| **Maximum** | 30 | A steady 30 FPS once a map is going, at full size or higher |

If you change a setting yourself, the preset switches to **Custom**.

## Where it's at

You can play it. All nine campaigns are in, along with skirmish, custom maps, cutscenes, saving and sound, and it works in Classic, Reforged and Definitive Edition graphics.

On a Switch 2 we've played missions from the Prologue, Human, Orc and Night Elf campaigns, some of them many times over while working on the frame rate. All the graphics presets were tried there too.

The rest was tested on PC. A script has gone through every campaign mission, but it had to force the win on about 4 in 10 of them, so some could still be broken. If you get stuck in one, please [open an issue](https://github.com/portyport/ReforgedNX2/issues).

Still to do:

* Get rid of the half second stop when a map first appears.
* Make Quality run at 60 FPS too.
* Play more of the campaigns on the console, from start to finish.
* Compare the computer players and the balance with the original game.
* Lua maps only work with one human player for now.
* The extra replay view shows heroes, units and resources, but not what each player is building yet.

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
| **+** / **−** | Game menu (press it twice for cheats) / chat |
| D-pad in menus | Move between buttons, sliders and lists |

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
* The art in the screenshots belongs to Blizzard Entertainment.
* No game files, keys, cracks or DRM bypasses are included. Blizzard's program is neither needed nor changed. You supply your own legally bought copy.
* The source is under the **MIT licence** (see [LICENSE](https://github.com/portyport/ReforgedNX2/blob/main/LICENSE)). The `reforged.nro` download includes FFmpeg, so that file is under the GPL. Bundled and linked libraries keep their own licences.
* Homebrew is at your own risk. It can get a console banned from Nintendo's online services.
