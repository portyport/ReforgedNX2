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
<td align="center" width="50%"><a href="docs/images/settings-quality.jpg"><img src="docs/images/settings-quality.jpg" alt="Image quality"></a><br>Image quality</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/settings-gameplay.jpg"><img src="docs/images/settings-gameplay.jpg" alt="Gameplay settings"></a><br>Gameplay settings</td>
<td align="center" width="50%"><a href="docs/images/settings-quenching.jpg"><img src="docs/images/settings-quenching.jpg" alt="Quenching Mod"></a><br>Quenching Mod</td>
</tr>
</table>

This is a homebrew engine that plays Warcraft III on the Switch 2. It runs natively, not through an emulator, and loads the game files you copy over from your PC install.

It is currently built for version **3.0.1.24371** of the game.

* Reign of Chaos and The Frozen Throne in one app, with every campaign on one screen.
* All three graphics modes from the current PC version: **Classic**, **Reforged** and **Definitive Edition**.
* Five graphics presets, from 120 FPS to best looking, or set everything yourself.
* A controller layout made for handheld play, plus USB mouse and keyboard.
* Campaigns, skirmish against the computer, custom maps (JASS and Lua), saving and loading.
* The [Quenching Mod](#quenching-mod), which we recommend for the best experience. It's optional.

> **Status: beta.** It runs well and you can play it now. Expect some bugs.

## You need to own the game

**No game files are included.** You need to buy [Warcraft III: Reforged](https://warcraft3.blizzard.com/) from Blizzard and use the files from your own install. It won't run without them.

## What you need

| | |
|---|---|
| Console | A Nintendo Switch 2 that runs homebrew through [kaiHEN](https://github.com/ouncebrew/kaihen) |
| Game | Your own copy of Warcraft III: Reforged, installed on a PC. Currently built for version `3.0.1.24371` |
| SD card | About 35 GB free |
| The app | [Download it](https://github.com/portyport/ReforgedNX2/releases/latest), or [build it yourself](docs/BUILDING.md) |

## Quick start

1. **Buy and install** Warcraft III: Reforged on your PC through Battle.net, and let it finish downloading.
2. **Download** `reforged-quenching.nro` from the [latest release](https://github.com/portyport/ReforgedNX2/releases/latest). It has the [Quenching Mod](#quenching-mod) in it, which we recommend. If you don't want the mod, get `reforged.nro`, which is much smaller.
3. **Copy** the NRO, plus `Data` and `.build.info` from your Warcraft III folder, to the SD card:

   ```
   /switch/reforged-nx/
       reforged-quenching.nro   (or reforged.nro)
       game/
           .build.info
           Data/
   ```

   To copy over a USB cable, use [NS2xUSBDirect](https://github.com/blueshockz47/NS2xUSBDirect).
4. **Start it** from the Homebrew Menu (hold **R** while launching a game).

The full walkthrough and fixes for common problems are in **[docs/SETUP.md](docs/SETUP.md)**.

## Graphics presets

Pick one under Options, Video. These numbers are from playing campaign missions on a Switch 2 in handheld, in Reforged graphics without the Quenching Mod, once the map had started.

| Preset | Frame limit | How it ran |
|---|---|---|
| **Speed** | 120 | 83 to 120 FPS. The 3D view drops to half size, so it looks softer |
| **Performance** | 60 | 59 to 60 FPS |
| **Balanced** | 60 | 55 to 60 FPS, a bit less in the biggest fights |
| **Quality** | 60 | 30 to 54 FPS. The 3D view is always full size |
| **Maximum** | 30 | A steady 30 FPS once a map is going, at full size or higher |

If you change a setting yourself, the preset switches to **Custom**.

## Quenching Mod

The [Quenching Mod](https://github.com/QuenchingCommunity) gives Reforged new light, ground, trees and plants. **We recommend it for the best experience.** You can switch it on or off on the main menu under **Quenching Mod**. There are three looks:

* **Versus** is bright with short shadows, and units stand out more.
* **Standard** is in between, for most games.
* **RPG** is darker and richer, for campaigns and custom maps.

The easiest way is `reforged-quenching.nro` from the [releases](https://github.com/portyport/ReforgedNX2/releases/latest), which has the mod's files inside. It starts with the mod on and the Balanced preset. You can also set up the complete mod from your own download. Both are explained in **[docs/QUENCHING.md](docs/QUENCHING.md)**.

The mod is a bit heavier than normal Reforged graphics. On a Switch 2 with the Standard look, the second prologue mission held 30 FPS on Maximum, and Night Elf chapter 7 ran at about 47 FPS on Balanced. If a map with a big forest is slow, tick **Lighter Trees** on the same page.

### What it looks like

Reforged graphics without the mod on Maximum, next to the mod on Balanced. You can also [download a sharper copy](https://github.com/portyport/ReforgedNX2/raw/main/docs/images/quenching/reforged-vs-quenching.mp4) (9 MB).

<img src="docs/images/quenching/reforged-vs-quenching.webp" width="100%" alt="Video comparing Reforged graphics with and without the Quenching Mod">

The same spots without the mod and with each look, in Reforged graphics on the highest settings. Click a picture to see it larger.

<details open>
<summary><b>Grass and forest</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/grass-off.jpg"><img src="docs/images/quenching/grass-off.jpg" alt="Grass and forest, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/grass-versus.jpg"><img src="docs/images/quenching/grass-versus.jpg" alt="Grass and forest, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/grass-standard.jpg"><img src="docs/images/quenching/grass-standard.jpg" alt="Grass and forest, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/grass-rpg.jpg"><img src="docs/images/quenching/grass-rpg.jpg" alt="Grass and forest, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

<details>
<summary><b>Water</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/water-off.jpg"><img src="docs/images/quenching/water-off.jpg" alt="Water, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/water-versus.jpg"><img src="docs/images/quenching/water-versus.jpg" alt="Water, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/water-standard.jpg"><img src="docs/images/quenching/water-standard.jpg" alt="Water, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/water-rpg.jpg"><img src="docs/images/quenching/water-rpg.jpg" alt="Water, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

<details>
<summary><b>Cave</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/cave-off.jpg"><img src="docs/images/quenching/cave-off.jpg" alt="Cave, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/cave-versus.jpg"><img src="docs/images/quenching/cave-versus.jpg" alt="Cave, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/cave-standard.jpg"><img src="docs/images/quenching/cave-standard.jpg" alt="Cave, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/cave-rpg.jpg"><img src="docs/images/quenching/cave-rpg.jpg" alt="Cave, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

<details>
<summary><b>Ashenvale</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/ashenvale-off.jpg"><img src="docs/images/quenching/ashenvale-off.jpg" alt="Ashenvale, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/ashenvale-versus.jpg"><img src="docs/images/quenching/ashenvale-versus.jpg" alt="Ashenvale, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/ashenvale-standard.jpg"><img src="docs/images/quenching/ashenvale-standard.jpg" alt="Ashenvale, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/ashenvale-rpg.jpg"><img src="docs/images/quenching/ashenvale-rpg.jpg" alt="Ashenvale, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

<details>
<summary><b>Snow</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/snow-off.jpg"><img src="docs/images/quenching/snow-off.jpg" alt="Snow, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/snow-versus.jpg"><img src="docs/images/quenching/snow-versus.jpg" alt="Snow, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/snow-standard.jpg"><img src="docs/images/quenching/snow-standard.jpg" alt="Snow, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/snow-rpg.jpg"><img src="docs/images/quenching/snow-rpg.jpg" alt="Snow, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

<details>
<summary><b>The Barrens</b></summary>

<table>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/barrens-off.jpg"><img src="docs/images/quenching/barrens-off.jpg" alt="The Barrens, Without the mod"></a><br>Without the mod</td>
<td align="center" width="50%"><a href="docs/images/quenching/barrens-versus.jpg"><img src="docs/images/quenching/barrens-versus.jpg" alt="The Barrens, Versus"></a><br>Versus</td>
</tr>
<tr>
<td align="center" width="50%"><a href="docs/images/quenching/barrens-standard.jpg"><img src="docs/images/quenching/barrens-standard.jpg" alt="The Barrens, Standard"></a><br>Standard</td>
<td align="center" width="50%"><a href="docs/images/quenching/barrens-rpg.jpg"><img src="docs/images/quenching/barrens-rpg.jpg" alt="The Barrens, RPG"></a><br>RPG</td>
</tr>
</table>

</details>

## Out of scope

These aren't planned:

* **Battle.net.** No online play, matchmaking, ladder or account features through Blizzard's servers.
* **Forsaken Kingdom campaign.** Its maps look encrypted, and this project doesn't break protection.
* **World Editor.** You can play custom maps but not make them.

## Controls

It plays like a mouse and keyboard. The left stick is the mouse pointer, A and B are the mouse buttons, and holding ZL, ZR or R gives the other buttons a second job.

| Button | What it does |
|---|---|
| Left stick | Move the pointer. Push it to the edge of the screen to scroll the camera |
| Left stick, pressed in | Show life bars while held |
| Right stick | Move the camera |
| Right stick, pressed in | Learn hero skills |
| **A** | Left click: select, press buttons. Hold it and move the stick to drag a box around units. Press it twice quickly on a unit to select all of that type on screen |
| **B** | Right click: move, attack, gather |
| **X** | Cancel. Also skips story scenes |
| **Y** | Attack: then point at a target or the ground and press A |
| D-pad left | Go to your town hall. Press again for the next one if you have several |
| D-pad up | Select your first hero. Press twice quickly to go to them |
| D-pad right | Go to the last alert, for example where you're being attacked |
| D-pad down | Select an idle worker and go to them. Keep pressing for the others |
| **L** (hold) | Same as Shift: queue up orders, or add units to the selection |
| **R** (tap) | Switch to the next type of unit in your selection |
| **+** | Game menu. Press it twice quickly for cheats (single-player only) |
| Hold **+**, then press D-pad up / down | Quick save / quick load (single-player only) |
| **−** | Chat, typed on the on-screen keyboard. **B** closes the message box |
| Hold **L** / **ZL** / **ZR**, then press **+** | Quests / allies / message log |
| **+** and **−** together | Quit the game |
| **B** or **+** during a cinematic | Skip it |

### Skills and items

The command card is the 4 by 3 grid of skills at the bottom right. Each row has its own trigger, and the buttons follow the skills from left to right.

| Hold | 1st | 2nd | 3rd | 4th |
|---|---|---|---|---|
| **ZL**: top row | D-pad left | D-pad right | Y | A |
| **ZL + ZR**: middle row | D-pad left | D-pad right | Y | A |
| **ZR**: bottom row | Y | X | B | A |

The rest of the buttons cover your items and other heroes:

| Hold | Button | What it does |
|---|---|---|
| **ZR** | D-pad up, right, left, down | Items 1, 2, 3, 4 |
| **ZL** | D-pad down, B | Items 5, 6 |
| **ZL** | D-pad up, X | Heroes 2, 3 |
| **ZL** | Right stick | Zoom in and out. Press the stick to reset it |

You don't have to memorise this. While you hold a trigger, the game shows the right button on each skill and item.

* **To see what a skill does,** keep its button held. It's highlighted and its description pops up.
* **To use it,** let go of the button. A quick tap works too.
* **To cancel,** let go of ZL or ZR first and keep the skill's button held for a moment.

If the skill needs a target, point at it with the left stick and press A. B or X cancels.

Some skills, like Heal, can cast on their own. Point at the skill in the grid and press B to turn that on or off.

**Auto Aim** picks the target for your heroes' skills, so you don't have to point. Attack spells go to the strongest enemy nearby, and heals and shields go to the friend who needs them most. If there's nobody to aim at, you point as usual. It's off by default. To turn it on, go to Options, then Gameplay.

### Building and menus

When you open a menu like Build or a hero's skills, the D-pad moves between the choices, A picks one and B goes back. For a building, point at where you want it and press A.

The D-pad also moves around the skill grid while the pointer is resting on it.

The game menu, options and save screens work the same way. You can also use the pointer.

### Control groups

Hold **R** to use the eight control groups. Tap a group's button to select it, or hold the button for half a second to save your current units to it. Tap it twice quickly to move the camera to the group.

| Group | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|
| **R** + | D-pad left | D-pad up | D-pad right | D-pad down | Y | X | A | B |

### Custom maps that use the keyboard

Some custom maps, like racing maps, are played with keyboard keys. In those, the D-pad is the arrow keys, the left stick is W, A, S and D, ZR is W and ZL is S.

### Changing the layout

This is the **Handheld** layout. To try **Standard** or **Classic**, or to change the pointer speed, go to Options, then Controller.

## Documentation

| | |
|---|---|
| [docs/SETUP.md](docs/SETUP.md) | Installing it, folder layout, troubleshooting |
| [docs/QUENCHING.md](docs/QUENCHING.md) | Playing with the Quenching Mod |
| [docs/BUILDING.md](docs/BUILDING.md) | Building the NRO and the PC version |
| [docs/CREDITS.md](docs/CREDITS.md) | Credits and licences |

## Reporting bugs

Open an issue with the map, the graphics mode, what you did, and `reforged.log` from `/switch/reforged-nx/`. Check the log for anything private first. **Please don't ask for, link to, or attach game files.**

## What this project added

* **Reforged and Definitive graphics.** The original engine only had Classic. The lighting, materials, water, plants, particle effects and facial animation were all written for this project.
* **The Quenching Mod on this engine.** The mod's own shaders only work in Blizzard's game, so we wrote new ones for its three looks, with their lighting and cloud shadows. We also converted the mod's files so they load here, fixed the ground being too dark in Definitive Edition, and added the Lighter Trees setting. The art is still the Quenching Community's.
* **A Vulkan renderer**, which the Switch 2 version runs on.
* **The Switch 2 port**, with a handheld controller layout, and menus you can use with the D-pad.
* **Support for game version 3.0.1.** The original engine couldn't open a Reforged install. This one reads its archives, models, voices and campaigns.
* **Graphics presets**, from 120 FPS to best looking. All but the top two lower the 3D resolution when they need to hold the frame rate.
* **Speed.** Forests and big battles are lighter to draw, music and big files load in the background, and a lot of stutter is gone.
* **Lua maps.** Custom maps written in Lua load, play and save.
* **A new settings screen** that explains each setting.
* **Auto Aim** for hero spells, and a cheat menu for single-player.

## Built off the backs of kings

* **[open-work-work](https://github.com/saschb2b/open-work-work)** by saschb2b and contributors. This is a fork of their engine. Most of the game logic is theirs, and so is the Classic renderer we built on.
* **[openwarcraft3](https://github.com/corepunch/openwarcraft3)** by corepunch, the engine open-work-work itself grew from.
* **[W3AndroidEngine / Warsmash Reforged](https://github.com/nikoltu/W3AndroidEngine)** by nikoltu, which carries on Retera's Warsmash. It showed how the newer Reforged formats behave. It was used as a reference only, and none of its code is in here.
* **[Quenching Mod](https://github.com/QuenchingCommunity/Quenching-Assets)** by the Quenching Community, for the mod itself: the files in [mods/quenching](https://github.com/portyport/ReforgedNX2/tree/main/mods/quenching) are theirs, and our three Quenching looks follow the mod's.
* **[kaiHEN](https://github.com/ouncebrew/kaihen)**, **[libounce](https://github.com/ouncebrew/libounce)** and **[OunceVK](https://github.com/ouncebrew/ouncevk)** by ouncebrew, for Switch 2 homebrew and the Vulkan driver.
* **[devkitPro](https://devkitpro.org/)**, **libnx**, **Mesa/NVK**, **FFmpeg**, **SDL** and **Lua**.

The full list with licences is in [docs/CREDITS.md](docs/CREDITS.md).

## Legal

* This is an unofficial fan project. **It is not affiliated with, endorsed by, or sponsored by Blizzard Entertainment, Microsoft or Nintendo.**
* *Warcraft*, *Reign of Chaos*, *The Frozen Throne* and *Reforged* are trademarks of Blizzard Entertainment, Inc. The names are used only to say what this works with.
* The art in the screenshots belongs to Blizzard Entertainment. So does the original art behind some of the Quenching Mod's files in `mods/quenching` and `reforged-quenching.nro`, which are fan edits.
* No unedited game files, keys, cracks or DRM bypasses are included. Blizzard's program is neither needed nor changed. You supply your own legally bought copy.
* The source is under the **MIT licence** (see [LICENSE](https://github.com/portyport/ReforgedNX2/blob/main/LICENSE)). The `reforged.nro` download includes FFmpeg, so that file is under the GPL. Bundled and linked libraries keep their own licences.
* Homebrew is at your own risk. It can get a console banned from Nintendo's online services.
