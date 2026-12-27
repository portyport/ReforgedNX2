# Credits and licences

## Engines

| Project | What it gave us | Licence |
|---|---|---|
| [open-work-work](https://github.com/saschb2b/open-work-work) by saschb2b and contributors | The engine this is a fork of: game rules, menus, renderer, sound, campaigns | MIT |
| [openwarcraft3](https://github.com/corepunch/openwarcraft3) by corepunch | The engine open-work-work was built from | MIT |
| [W3AndroidEngine (Warsmash Reforged)](https://github.com/nikoltu/W3AndroidEngine) by nikoltu, after Retera's Warsmash | A reference for how Reforged's newer formats and effects behave. **No code from it is used here** | AGPL-3.0 |

## Mods

| Project | What it gave us | Licence |
|---|---|---|
| [Quenching Mod](https://github.com/QuenchingCommunity/Quenching-Assets) by the Quenching Community | The art you see when you turn the mod on, and the three looks our shaders follow. The files in `mods/quenching` and in the Quenching build are theirs. Some are edits of Warcraft III's art, which belongs to Blizzard Entertainment. Their shaders and client are not included | CC0-1.0 for its assets, as its repository says. That doesn't cover Blizzard's part |

## Switch 2 homebrew

| Project | What it does | Licence |
|---|---|---|
| [kaiHEN](https://github.com/ouncebrew/kaihen) | Runs homebrew on the Switch 2 | ISC (the parts linked here) |
| [libounce](https://github.com/ouncebrew/libounce), after [libnx](https://github.com/switchbrew/libnx) | The system library for Switch 2 homebrew | ISC |
| [OunceVK](https://github.com/ouncebrew/ouncevk), after [Mesa](https://www.mesa3d.org/)'s NVK | The Vulkan driver | MIT, zlib and others |
| [devkitPro](https://devkitpro.org/) | The compiler and most of the libraries | Various |

## Bundled in this repository

| Library | Where | Licence |
|---|---|---|
| [Lua 5.3.6](https://www.lua.org/) | `vendor/lua` | MIT, in `lua.h` |
| [blast](https://github.com/madler/zlib/tree/master/contrib/blast) by Mark Adler | `vendor/blast` | zlib-style, in `blast.h` |
| [minimp3](https://github.com/lieff/minimp3) | `vendor/minimp3` | CC0 |
| GL Shader by corepunch | `vendor/gl_shader` | MIT |
| [stb](https://github.com/nothings/stb) by Sean Barrett | `renderer/stb` | MIT or public domain |
| Wayland colour protocols | `vendor/wayland` | MIT, in each file |
| [Noto Sans](https://fonts.google.com/noto) | `share/fonts` | SIL Open Font License, in `OFL.txt` |

## Linked when you build

| Library | Licence |
|---|---|
| [FFmpeg](https://ffmpeg.org/) | GPL 2 or later, the way devkitPro builds it |
| [dav1d](https://code.videolan.org/videolan/dav1d) | BSD 2-Clause |
| [zlib](https://zlib.net/) and [bzip2](https://sourceware.org/bzip2/) | Their own permissive licences |
| [SDL 2](https://www.libsdl.org/) (PC build only) | zlib |

The source in this repository is MIT. An NRO built with devkitPro's FFmpeg falls under the GPL as a whole, so if you pass one on, you have to offer the complete source with it. For our own download, `licences.txt` on the [release page](https://github.com/portyport/ReforgedNX2/releases/latest) has all the licences and says where the source is.

## Other

* **id Software.** openwarcraft3's structure follows Quake 2, which they released as open source.
