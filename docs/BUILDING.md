# Building

You don't need any game files to build.

## Switch 2

The build runs on Windows and Linux. The tools take about 3 GB. It takes about a minute and makes `build/switch2/reforged.nro`. Keep the `.elf` next to it: it turns the addresses in a crash report into function names.

### On Windows

You don't need Linux or WSL.

1. Install [Python 3](https://www.python.org/downloads/windows/) and [Git](https://git-scm.com/downloads/win).
2. Run the [devkitPro installer](https://github.com/devkitPro/installer/releases/latest). Keep **Minimal System** and **Switch Development** ticked and leave the folder as `C:\devkitPro`. It puts its own tools at the front of the system `PATH`.
3. Open `C:\devkitPro\msys2\msys2_shell.bat` and install the Switch 2 devkit, [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), and the libraries:

   ```bash
   curl -LO https://raw.githubusercontent.com/ouncebrew/ounce-devkit/main/install.sh
   sh install.sh
   pacman -S switch-sdl2 switch-ffmpeg switch-dav1d switch-bzip2 switch-zlib
   ```

4. Open a new PowerShell window and build:

   ```powershell
   git clone https://github.com/portyport/ReforgedNX2.git
   cd ReforgedNX2
   py port\switch2\build.py
   ```

### On Linux

1. Install Python 3 and [devkitPro pacman](https://devkitpro.org/wiki/devkitPro_pacman).
2. Install [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) with its `install.sh`.
3. Install the libraries:

   ```bash
   sudo dkp-pacman -S switch-sdl2 switch-ffmpeg switch-dav1d switch-bzip2 switch-zlib
   ```

4. Build, in the folder of this repository:

   ```bash
   python3 port/switch2/build.py
   ```

### With the Quenching Mod inside

Add `--quenching`. It makes the normal build and a second one, `build/switch2/reforged-quenching.nro`, with the files from `mods/quenching` inside:

```powershell
py port\switch2\build.py --quenching
```

If you prepared the full mod yourself ([guide](QUENCHING.md#the-full-mod)), you can put that in instead with `--quenching FOLDER`. Keep that build to yourself, because it also has unedited copies of Blizzard's files in it.

### If you change a shader

The shaders come ready-made in `port/switch2/ready`, so you don't need a second compiler. After changing one, install the packages listed under [PC](#pc) and make them again:

```bash
python3 port/switch2/build.py --shaders make
```

`bash port/switch2/tests/run.sh` checks the console code for input, sound and files on your PC. It needs those packages too.

## PC

For working on the engine without a console. This part is for Linux. On Windows it works in WSL with Ubuntu; keep the source inside WSL's own file system, because building from `/mnt/c` is very slow.

On Ubuntu or Debian:

```bash
sudo apt-get install build-essential python3 pkg-config libsdl2-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libgl-dev libegl-dev libgles-dev libjpeg-dev zlib1g-dev \
  libwayland-dev libwayland-bin libvulkan-dev glslang-tools
```

No root? `tools/nx/fetch-deps.sh` unpacks the same packages into your home folder. Run `source tools/nx/env.sh` in the shell before you build.

Then:

```bash
make -j8 BUILD=release FFMPEG=1 build
build/bin/openwarcraft3 -data "/path/to/Warcraft III"
```

Add `GL_BACKEND=vulkan` and a build folder of its own for the renderer the Switch 2 uses:

```bash
make -j8 BUILD=release FFMPEG=1 GL_BACKEND=vulkan \
  BIN_DIR=build/vk/bin LIB_DIR=build/vk/lib SHARE_INSTALL=build/vk/share build
```

If you just want to play on a PC, use [open-work-work](https://github.com/saschb2b/open-work-work) instead.

## How the source is laid out

| | |
|---|---|
| `port/switch2/` | Everything specific to the console: video, input, sound, threads, files |
| `renderer/` | The renderer. `renderer/vk/` is the Vulkan part |
| `games/warcraft-3/` | The game rules, menus, file formats, JASS and Lua |
| `client/`, `server/`, `common/`, `shared/`, `sound/` | The rest of the engine |
| `vendor/` | Bundled libraries |

Many comments point to files under `docs/` that aren't here. Most of those are in [open-work-work's docs](https://github.com/saschb2b/open-work-work/tree/main/docs).

The engine's own test suite isn't here either, because some of its test files are too close to Blizzard's originals to share.
