# Setup guide

## 1. Get the game

You need your own copy of **Warcraft III: Reforged**. Buy it from [Blizzard](https://warcraft3.blizzard.com/), install it on a PC with the Battle.net app, and start it once to be sure the download is complete.

This was made and tested with version `3.0.1.24371`. Blizzard's updates may break something. If one does, please open an issue with your version number.

To find the install folder, open Battle.net, pick Warcraft III, click the cog next to **Play**, then **Show in Explorer**. It is usually:

```
C:\Program Files (x86)\Warcraft III
```

## 2. Get the console ready

Your Switch 2 has to run homebrew through [kaiHEN](https://github.com/ouncebrew/kaihen). Follow their instructions, and only download it from them: they warn about fake versions going around.

You need about 35 GB free on the SD card.

## 3. Get the app

Download one of these from the [latest release](https://github.com/portyport/ReforgedNX2/releases/latest). You don't need the other files there.

* `reforged-quenching.nro` has the [Quenching Mod](QUENCHING.md) in it and starts with it on. We recommend this one. It's about 450 MB.
* `reforged.nro` is the same app without the mod.

You can also [build it yourself](BUILDING.md). It ends up in `build/switch2/`.

## 4. Copy the files

Make the folder `switch/reforged-nx` on the SD card and fill it like this:

```
/switch/reforged-nx/
    reforged-quenching.nro   <- the app (or reforged.nro)
    game/
        .build.info     <- from your Warcraft III folder
        Data/           <- from your Warcraft III folder, about 33 GB
```

* `.build.info` starts with a dot. If you can't see it, turn on **View > Show > Hidden items** in Explorer.
* You don't need `_retail_` or anything else from the install.
* Copy, don't move. Your PC install stays as it is.

You can put the SD card in a card reader, or copy over a USB cable.

### Over USB

We recommend [NS2xUSBDirect](https://github.com/blueshockz47/NS2xUSBDirect) by blueshockz47. It's a homebrew app that makes the SD card show up on your PC, with nothing to install there.

1. Get the install ZIP from its [releases page](https://github.com/blueshockz47/NS2xUSBDirect/releases) and copy the `switch` folder in it to the SD card.
2. Start NS2xUSBDirect on the console.
3. Take the console out of the dock and connect the bottom USB-C port to your PC. Use a data cable, not one that only charges.
4. On Windows, open **This PC > Nintendo Switch 2 > SD Card** and copy the files into `switch/reforged-nx`.

Keep the app open and the cable in until the copy is done. It doesn't replace files that are already there, so delete the old NRO before you copy a new one.

If a long copy breaks off, this script carries on where it stopped. Run it from the folder of this repository while the SD card is visible in Explorer:

```powershell
.\port\switch2\tools\deploy-switch2.ps1 -Path C:\path\to\reforged.nro
.\port\switch2\tools\deploy-switch2.ps1 -Folder reforged-nx/game -Path "C:\Program Files (x86)\Warcraft III\Data", "C:\Program Files (x86)\Warcraft III\.build.info"
```

Add `-Check` to compare the sizes without copying anything.

## 5. Start it

1. Hold **R** while you launch a game. That opens the Homebrew Menu.
2. Pick **Reforged NX**.

Don't start it from the album. Homebrew gets too little memory there, and the app will tell you so.

The first load takes longer than later ones.

## What it writes

Everything stays inside `/switch/reforged-nx/`:

| | |
|---|---|
| `save/` | Settings, saved games and downloaded maps. Back this up to keep your progress |
| `reforged.log` | Log of the last start |
| `reforged-previous.log` | Log of the start before that |

## If something goes wrong

| | |
|---|---|
| **Warcraft III was not found** | The files are in the wrong place. Check that `/switch/reforged-nx/game/Data` exists, and not `game/Warcraft III/Data` |
| **There is too little memory in this mode** | You started it from the album. Hold **R** while launching a game instead |
| It starts but maps or textures are missing | The copy is probably incomplete. Run the script above with `-Check`, or copy `Data` again |
| It is slow | Options > Video: pick a faster preset, such as Performance or Speed. Classic graphics are the lightest |
| It crashes | Open an issue with both log files, the map and the graphics mode |

The FPS counter in the corner is on by default. To turn it off, set FPS Display to Off in Options > Video.
