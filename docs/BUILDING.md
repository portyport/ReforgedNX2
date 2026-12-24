# Building

Everything builds on Linux. On Windows, use WSL with Ubuntu, and keep the source inside WSL's own file system: building from `/mnt/c` is very slow.

You don't need any game files to build.

## Packages

On Ubuntu or Debian:

```bash
sudo apt-get install build-essential python3 pkg-config libsdl2-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libgl-dev libegl-dev libgles-dev libjpeg-dev zlib1g-dev \
  libwayland-dev libwayland-bin libvulkan-dev glslang-tools
```

No root? `tools/nx/fetch-deps.sh` unpacks the same packages into your home folder. Run `source tools/nx/env.sh` in the shell before you build.

## Switch 2

You also need:

1. [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64.
2. The Switch 2 devkit, [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), which brings libounce and OunceVK. Its README has the install steps.
3. A few libraries from devkitPro:

   ```bash
   sudo dkp-pacman -S switch-ffmpeg switch-dav1d switch-bzip2 switch-zlib
   ```

Then:

```bash
python3 port/switch2/build.py
```

The result is `build/switch2/reforged.nro`. Keep the `.elf` next to it: it turns the addresses in a crash report into function names.

`bash port/switch2/tests/run.sh` checks the console code for input, sound and files on your PC.

## PC

The PC build is handy for working on the engine without a console.

```bash
make -j8 BUILD=release FFMPEG=1 build
build/bin/openwarcraft3 -data "/path/to/Warcraft III"
```

Add `GL_BACKEND=vulkan` and a build folder of its own for the renderer the Switch 2 uses:

```bash
make -j8 BUILD=release FFMPEG=1 GL_BACKEND=vulkan \
  BIN_DIR=build/vk/bin LIB_DIR=build/vk/lib SHARE_INSTALL=build/vk/share build
```

If you just want to play on a PC, use [open-work-work](https://github.com/saschb2b/open-work-work) instead. It has proper releases.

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
