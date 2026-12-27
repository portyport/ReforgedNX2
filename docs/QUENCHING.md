# Playing with the Quenching Mod

The [Quenching Mod](https://github.com/QuenchingCommunity) changes how Reforged looks: new light, ground, trees and plants. We recommend it for the best experience. It's optional, and you can turn it on and off from the main menu.

There are two ways to get it.

| | The Quenching build | The full mod |
|---|---|---|
| What you do | Download one file | Download the mod and run a script on your PC |
| Size on the SD card | About 450 MB | About 600 MB more |
| What you get | Everything the port uses | The same, from your own download |

## The easy way: the Quenching build

Each [release](https://github.com/portyport/ReforgedNX2/releases/latest) has a second file, `reforged-quenching.nro`. It's the same port with the mod's files inside.

1. Copy `reforged-quenching.nro` to `/switch/reforged-nx/` on the SD card. You still need your own game files there (see [SETUP.md](SETUP.md)).
2. Start it. The mod is already on, with the Standard look. You can [change the look or turn it off](#turn-it-on-or-off) from the main menu.

It uses the same settings and saves as the normal build. You can keep both on the card or only one.

The mod also uses some of Warcraft III's files without changing them. Those aren't in this build, and it takes them from your own copy of the game. That works with game version 3.0.1.24371. With another version, some trees and plants may look like the normal game's.

## The full mod

You need a PC with [Python](https://www.python.org/downloads/) 3.9 or newer and about 10 GB free while the script runs.

### 1. Download the mod

Get these from the Quenching Community's GitHub:

| File | From | Needed for |
|---|---|---|
| `QMF3.7-Full.7z` (1.7 GB) | [Quenching-Assets releases](https://github.com/QuenchingCommunity/Quenching-Assets/releases) | Everything |
| `QMC-3.7.1-Win-x64.zip` (260 MB) | [Quenching-Client releases](https://github.com/QuenchingCommunity/Quenching-Client/releases) | Only if you play in Definitive Edition graphics |

You don't have to install or run the client. The script only reads the ZIP.

If you download the full package as two ZIP files (`-A` and `-B`) instead, you need both.

### 2. Run the script

Download this repository (**Code > Download ZIP**) and unpack it. Open PowerShell in that folder and run:

```powershell
py -3 -m pip install Pillow
```

```powershell
py -3 tools/quenching/setup.py "$HOME\Downloads\QMF3.7-Full.7z" "$HOME\Downloads\QMC-3.7.1-Win-x64.zip"
```

Leave out the second file if you don't use Definitive Edition. When it's done, there's a new folder called `quenching`.

### 3. Copy it to the SD card

Put the `quenching` folder next to `reforged.nro`:

```
/switch/reforged-nx/
    reforged.nro
    game/
    quenching/
        files.txt
        data.000
```

This works with either build. If the folder is there, it's used instead of the files inside the Quenching build.

## Turn it on or off

The Quenching build has the mod on the first time you start it. With the normal build and your own download you turn it on yourself.

1. Start the game and pick **Quenching Mod** on the main menu.
2. Tick **Use the Quenching Mod** and choose a look:
   * **Versus** is bright with short shadows, and units stand out more.
   * **Standard** is in between, for most games.
   * **RPG** is darker and richer, for campaigns and custom maps.
3. Press **OK**. The next map you start uses it.

Your graphics have to be set to Reforged or Definitive Edition, under Options, Video. The mod doesn't work with Classic.

To go back to normal, untick it.

## If it's slower

The mod's trees have a lot more leaves than the normal ones, so maps with big forests run slower. On a Switch 2, in Reforged graphics with the Standard look, the second prologue mission held 30 FPS on Maximum, and Night Elf chapter 7 ran at about 47 FPS on Balanced. Two things help:

* Tick **Lighter Trees** on the Quenching Mod page. That uses the mod's trees from 2018, which have less detail and look a bit different.
* Pick a lower preset under Options, Video.

## How close is it?

The ground, trees, plants and day and night come from the mod. Its shaders are compiled for Windows and Mac and we couldn't find their source, so we wrote our own to match the three looks. It won't look exactly like it does on PC.

## Credit

The Quenching Mod is made by the [Quenching Community](https://github.com/QuenchingCommunity), and all credit for their work goes to them. The files in [mods/quenching](https://github.com/portyport/ReforgedNX2/tree/main/mods/quenching) and in the Quenching build come from their [Quenching-Assets](https://github.com/QuenchingCommunity/Quenching-Assets) repository, which they publish under CC0 1.0. Some of them are edits of Warcraft III's art, and that art belongs to Blizzard Entertainment. The Quenching Community isn't involved in this port, so please report problems with it here and not to them.
