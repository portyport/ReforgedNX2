# Building

You don't need any game files to build.

## Switch 2

You need:

1. Python 3.
2. [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64.
3. The Switch 2 devkit, [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), which brings libounce and OunceVK. Its README has the install steps.
4. A few libraries from devkitPro:

   ```bash
   sudo dkp-pacman -S switch-ffmpeg switch-dav1d switch-bzip2 switch-zlib
   ```

Then, in the folder of this repository:

```bash
python3 port/switch2/build.py
```

It takes about a minute. The result is `build/switch2/reforged.nro`. Keep the `.elf` next to it: it turns the addresses in a crash report into function names.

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
