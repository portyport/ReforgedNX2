#!/usr/bin/env python3
"""Builds the Switch 2 program, build/switch2/reforged.nro: the engine, the game's modules and the Vulkan renderer in one
static NRO. Run it in the Linux checkout (tools/nx/w.sh python3 port/switch2/build.py). docs/nx/switch2.md explains it.

Each module compiles as one unit, as in port/web/build-engine.py, because modules that are libraries elsewhere define
the same names; the web build's headers keep those apart. The host build of the Vulkan renderer compiles the shaders."""
import argparse
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PRO = Path(os.environ.get("DEVKITPRO", "/opt/devkitpro"))
OUNCE = PRO / "libounce"
PORTLIBS = PRO / "portlibs"
TOOL = PRO / "devkitA64/bin/aarch64-none-elf-"
WC3 = "games/warcraft-3"
SHADERS = "build/vk/obj/vk/vk_shaders.inc"
VK_TREE = ["GL_BACKEND=vulkan", "BUILD=release", "FFMPEG=1", "BIN_DIR=build/vk/bin", "LIB_DIR=build/vk/lib",
           "SHARE_INSTALL=build/vk/share"]


# The Lua library and the files that know its structures: a module apart from the bridge files beside them.
LUA_LIBRARY = ("lua_vendor.c", "lua_image_calls.c", "lua_image_load.c", "lua_image_save.c")


def sources(*folders, exclude=()):
    found = []
    for folder in folders:
        for path in sorted((ROOT / folder).rglob("*.c")):
            relative = path.relative_to(ROOT).as_posix()
            if "/tests/" not in relative and path.name not in exclude:
                found.append(relative)
    return found


def modules():
    return {
        # shared/test.c's TEST macro must not reach blast.c, where TEST turns on a main of its own.
        "shared": sources("shared", exclude=("test.c",)) + ["vendor/blast/blast.c"],
        "test_harness": ["shared/test.c"],
        "jass": sources(WC3 + "/jass", WC3 + "/lua", exclude=LUA_LIBRARY),
        "lua": [WC3 + "/lua/" + name for name in LUA_LIBRARY],
        "parser": [WC3 + "/sheet/parser.c"],
        "sheet": [WC3 + "/sheet/sheet.c"],
        "renderer": sources("renderer", WC3 + "/renderer", exclude=("r_hdr_wayland.c",)),
        "game": sources(WC3 + "/game"),
        "menu": sources(WC3 + "/menu"),
        "wc3_common": sources(WC3 + "/common", exclude=("world_w3.c",)),
        "engine": sources("client", "server", "common", "sound", exclude=("sv_routing.c",)) +
                  [WC3 + "/common/world_w3.c"],
        "platform": sources("port/switch2/src"),
    }


def cpu_flags():
    """SWITCH2_CPU of libounce, so the toolchain's choice is not repeated here."""
    text = (OUNCE / "switch2_cpu.mk").read_text()
    match = re.search(r"^SWITCH2_CPU\s*:?=\s*(.+)$", text, re.M)
    if not match:
        sys.exit("no SWITCH2_CPU in " + str(OUNCE / "switch2_cpu.mk"))
    return match.group(1).split()


def compile_flags(debug):
    arch = [*cpu_flags(), "-mtp=soft", "-fPIE"]
    return arch, [
        *arch, "-std=gnu11", "-O2", "-fno-math-errno", "-fno-trapping-math", "-g1" if not debug else "-g", "-ffunction-sections", "-fdata-sections", "-fno-common", "-fsigned-char",
        "-Wall", "-Wno-char-subscripts", "-Wno-maybe-uninitialized", "-Wno-unused-function", "-Wno-format-truncation", "-Wno-stringop-truncation",
        "-Iport/switch2/include", "-I.", "-Ishared", "-Ishared/types", "-I" + WC3, "-I" + WC3 + "/common",
        "-I" + WC3 + "/game", "-I" + WC3 + "/game/api", "-I" + WC3 + "/game/skills",
        "-I" + str(Path(SHADERS).parent),
        # The Switch 2's own libraries come before the Switch 1's, of which only plain C ones are used.
        "-isystem", str(PORTLIBS / "switch2/include"), "-isystem", str(OUNCE / "include"),
        "-isystem", str(PORTLIBS / "switch/include"),
        "-D__SWITCH__", "-D__SWITCH2__", "-DWC3", "-DUSE_FOGOFWAR", '-DBZ_GAME="warcraft-3"', "-DBZ_VULKAN",
        "-DBZ_FFMPEG", "-DBZ_MSAA_SAMPLES=0", "-DBZ_COMPAT_WORKAROUNDS=1",
    ]


def module_flags(name):
    flags = []
    if name in ("game", "menu", "engine"):
        flags += ["-DSTB_FDF_IMPLEMENTATION", "-DSTB_FDF_GLOBALS"]
    if name == "engine":
        flags += ["-DBZ_CLIENT_WORLD", "-Dmain=SDL_main"]
    if name == "platform":
        flags += ["-Iport/switch2/src"]
    if name in ("game", "menu"):
        flags += ["-include", "port/web/src/web_fdf_namespace.h", "-DBZ_WEB_FDF_" + name.upper()]
    if name == "renderer":
        flags += ["-O3", "-include", "port/web/src/web_renderer_namespace.h"]
    return flags


def run(command, **options):
    return subprocess.run([str(part) for part in command], cwd=ROOT, env=dict(os.environ, DEVKITPRO=str(PRO)), **options)


def compile_module(name, files, out, flags):
    unit, obj, dep, log = (out / (name + ending) for ending in (".c", ".o", ".d", ".log"))
    command = [str(TOOL) + "gcc", *flags, *module_flags(name), "-MMD", "-MP", "-MF", dep, "-c", unit, "-o", obj]
    text = "/* " + " ".join(map(str, command)) + " */\n" + "".join('#include "{}"\n'.format(f) for f in files)
    if not unit.exists() or unit.read_text() != text:
        unit.write_text(text)
    if obj.exists() and dep.exists():
        needs = [Path(p) for p in dep.read_text().replace("\\\n", " ").split(":", 1)[1].split("\n", 1)[0].split()]
        built = obj.stat().st_mtime
        if all((ROOT / p).exists() and (ROOT / p).stat().st_mtime <= built for p in needs):
            return name, True, ""
    done = run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    log.write_text(done.stdout)
    if done.returncode:
        obj.unlink(missing_ok=True)
    return name, done.returncode == 0, done.stdout


def check_counter(elf):
    """The Switch 2 kills a program that reads CNTVCT_EL0; libounce's clock is the way to the time."""
    text = run([str(TOOL) + "objdump", "-d", elf], stdout=subprocess.PIPE, universal_newlines=True, check=True).stdout
    reads = [line for line in text.splitlines() if re.search(r"\b(cntvct_el0|s3_3_c14_c0_2)\b", line)]
    if reads:
        sys.exit("CNTVCT_EL0 is read {} times:\n{}".format(len(reads), "\n".join(reads[:20])))
    print("CNTVCT_EL0 reads: 0")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default="build/switch2")
    parser.add_argument("--debug", action="store_true", help="full debug information in the ELF")
    parser.add_argument("--only", nargs="*", help="compile these modules and stop")
    args = parser.parse_args()
    out = (ROOT / args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    run(["make", "-j8", *VK_TREE, SHADERS, "font"], check=True, stdout=subprocess.DEVNULL)

    arch, flags = compile_flags(args.debug)
    wanted = {name: files for name, files in modules().items() if not args.only or name in args.only}
    with ThreadPoolExecutor(8) as pool:
        results = list(pool.map(lambda item: compile_module(item[0], item[1], out, flags), wanted.items()))
    for name, good, text in results:
        print("[{}] {}".format(name, "ok" if good else "FAILED"))
        lines = [line for line in text.splitlines() if re.search(r"error|warning|undefined", line)]
        print("\n".join(lines[:25]), end="\n" if lines else "")
    if not all(good for _, good, _ in results):
        sys.exit(1)
    if args.only:
        return

    romfs = out / "romfs"
    shutil.rmtree(romfs, ignore_errors=True)
    shutil.copytree(ROOT / "share", romfs / "share")
    shutil.copytree(ROOT / WC3 / "share", romfs / "share/warcraft-3")
    (romfs / "share/warcraft-3/Scripts").mkdir(exist_ok=True)
    shutil.copy(ROOT / WC3 / "game/common.txt", romfs / "share/warcraft-3/Scripts/common.txt")

    elf, nacp, nro = out / "reforged.elf", out / "reforged.nacp", out / "reforged.nro"
    libs = ["avformat", "avcodec", "swresample", "swscale", "avutil"]
    link = [str(TOOL) + "gcc", "-specs=" + str(OUNCE / "switch.specs"), *arch, "-Wl,--gc-sections",
            *["-Wl,--wrap=" + name for name in WRAPPED],
            "-Wl,-Map," + str(out / "reforged.map"), "-o", elf, *[out / (name + ".o") for name in wanted],
            "-L" + str(PORTLIBS / "switch2/lib"), "-L" + str(OUNCE / "lib"), "-L" + str(PORTLIBS / "switch/lib"),
            "-Wl,--start-group", *["-l" + lib for lib in libs], *EXTRA_LIBS, "-Wl,--end-group",
            "-lvulkan", "-lnx", "-lm"]
    done = run(link, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    (out / "link.log").write_text(done.stdout)
    if done.returncode:
        missing = sorted(set(re.findall(r"undefined reference to `([^']+)'", done.stdout)))
        print(done.stdout[-3000:] if not missing else "undefined: " + " ".join(missing))
        sys.exit(1)
    check_counter(elf)
    version = run(["git", "describe", "--always", "--dirty"], stdout=subprocess.PIPE, universal_newlines=True).stdout.strip()
    run([PRO / "tools/bin/nacptool", "--create", "Reforged NX", "reforged-nx", version or "dev", nacp], check=True)
    run([PRO / "tools/bin/elf2nro", elf, nro, "--nacp=" + str(nacp), "--romfsdir=" + str(romfs)], check=True)
    print("{} ({:.1f} MB)".format(nro.relative_to(ROOT), nro.stat().st_size / 1e6))


EXTRA_LIBS = ["-ldav1d", "-lbz2", "-lz"]
# port/switch2/src takes these calls of the whole program over.
WRAPPED = ["exit", "pthread_create", "fopen", "open", "close", "fstat", "fsync", "rename"]

if __name__ == "__main__":
    main()
