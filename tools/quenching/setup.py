#!/usr/bin/env python3
"""Turns your own download of the Quenching Mod into the folder this port reads.

    py -3 tools/quenching/setup.py QMF3.7-Full.7z [QMC-3.7.1-Win-x64.zip] [--out quenching]

The first file is the mod's full package (.7z, its two .zip halves, or a folder it was unpacked to). The second, the
mod's Windows client, is only needed for Definitive Edition: its day and night for those graphics are in there. Nothing
of either is run. The result is files.txt and a few data files, to be copied to switch/reforged-nx/quenching on the card.

Needs Python 3.9 and Pillow (py -3 -m pip install Pillow). docs/nx/quenching.md describes what is taken and how it is
stored. The mod is the work of the Quenching community, https://github.com/QuenchingCommunity; this script has none of it.
"""
import argparse
import hashlib
import io
import json
import math
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

FORMAT = "reforged-nx quenching 1"   # common/casc_reader.inc, CASC_MOD_FORMAT
PART = 1 << 30                       # bytes of a data file; a card's FAT32 takes 4 GB, a copy over USB likes less
MAX_PARTS = 16                       # CASC_MOD_FILES
FRAME = 256 << 10                    # bytes of a stored frame, as the game cuts its own
SPAN = 30                            # bytes before a stored file's signature
TERRAINS = {"latest": "20", "decisive": "30", "2018": "18", "2016": "16", "retro": "00"}
LIGHT = "_light.w3mod:"  # over the rest when the player asks for lighter trees
TREES = {"latest": "d20", "2018": "d18", "2016": "d16"}
LOOKS = {"_versus.w3mod:": "versus", "_standard.w3mod:": "standard", "_rpg.w3mod:": "rpg"}

# Folders of the package the game asks for by name. The rest holds variants: of them only what a table or a model names.
OWN = ("buildings/", "doodads/", "environment/", "replaceabletextures/", "splats/", "terrainart/", "textures/", "units/")
VARIANTS = re.compile(r"^(?!(%s))|^doodads/que/|^replaceabletextures/(tree|cliff|water-trans|water-rel)/|/_setting/|_backup_"
                      % "|".join(OWN))
# What this port has no use for: the desktop game's compiled programs, pages, letters and source pictures.
UNUSED = re.compile(r"^(shaders|webui|fonts|campaign|_patch|environment/dnc)/|\.(psd|png|webm|gz|json|que|html|reg|w3x|facefx_ingame|mdx-unvio)$|/keep\.txt$")
STAND_IN = "?small"
PICTURES = (".dds", ".blp", ".tga", ".tif")
TABLES = ("terrainart/terrain.slk", "terrainart/clifftypes.slk", "units/unitskin.txt", "units/destructableskin.txt",
          "splats/splatdata.slk", "splats/ubersplatdata.slk", "splats/spawndata.slk", "environment/foliage/foliage.txt")
NAMED = re.compile(rb"[A-Za-z0-9_][A-Za-z0-9_ .\\/()'-]{2,250}\.(?:dds|tif|tga|blp|mdx|mdl)", re.I)


# What the mod's client keeps out of Definitive Edition: its units, buildings and water are Reforged's, as are most doodads,
# and the surroundings go with Reforged's strong suns.
REFORGED_ONLY = re.compile(r"environment/environmentmap/|buildings/|units/|doodads/(?!que/|terrain/|cinematic/)|"
                           r"replaceabletextures/water/|textures/shoreline(1|particlexy)\.")


def fail(text):
    sys.exit(f"setup.py: {text}")


# ------------------------------------------------------------------------------------------------- reading the download

def unpack(archive, folder, wanted=()):
    """Unpacks .zip here and .7z with the tar of Windows and macOS, or 7-Zip."""
    folder.mkdir(parents=True, exist_ok=True)
    if archive.suffix.lower() == ".zip":
        with zipfile.ZipFile(archive) as z:
            root = folder.resolve()
            for item in z.infolist():
                name = item.filename.replace("\\", "/")
                if wanted and not any(w in name for w in wanted):
                    continue
                if not (root / name).resolve().is_relative_to(root):
                    fail(f"{archive.name} has a file that points outside its folder: {name}")
                z.extract(item, folder)
        return
    windows_tar = Path("C:/Windows/System32/tar.exe")
    seven = shutil.which("7z") or shutil.which("7zz") or next(
        (str(p) for p in (Path("C:/Program Files/7-Zip/7z.exe"),) if p.exists()), None)
    tar = str(windows_tar) if windows_tar.exists() else shutil.which("bsdtar") or (shutil.which("tar") if sys.platform == "darwin" else None)
    if seven:
        command = [seven, "x", "-y", "-bso0", "-bsp0", f"-o{folder}", str(archive)]
    elif tar:
        command = [tar, "-xf", str(archive), "-C", str(folder)]
    else:
        fail("no program here opens .7z: install 7-Zip, or unpack the package yourself and name its folder")
    # tar complains about nameless entries of the package and unpacks the rest; what counts is what came out.
    done = subprocess.run(command, capture_output=True)
    if not any(folder.iterdir()):
        fail(f"cannot unpack {archive.name}: {done.stderr.decode(errors='replace')[-300:]}")


def find_root(folder):
    """The folder of the package that has the game's own folders in it."""
    for candidate in [folder, *sorted(p for p in folder.rglob("*") if p.is_dir() and len(p.relative_to(folder).parts) < 4)]:
        if (candidate / "units" / "unitskin.txt").is_file() and (candidate / "terrainart").is_dir():
            return candidate
    fail("this is not the mod's full package: it has no units/unitskin.txt (with the .zip package, name both halves)")


def client_files(archive, work):
    """The client's resources: day and night, and the tables of its other terrains. A folder, or None."""
    if archive is None:
        return None
    folder = archive
    if archive.is_file():
        folder = work / "client"
        unpack(archive, folder, ("assets/quenching/", "assets\\quenching\\"))
    for pack in sorted(folder.rglob("resources-*.7z")):
        unpack(pack, work / "resources")
    for base in (work / "resources", folder):
        for found in base.rglob("dnc30-de") if base.exists() else ():
            return found.parent.parent
    fail(f"{archive.name} is not the mod's Windows client: it has no dnc30-de")


# ------------------------------------------------------------------------------------------------------- day and night

def read_mdl(text):
    """The interval and the first light of a day and night model."""
    number = r"-?[\d.]+(?:[eE][-+]?\d+)?"
    light = text[text.index("Light \""):]
    light = light[:light.index("PivotPoints")] if "PivotPoints" in light else light
    interval = re.search(r"Interval\s*{\s*(\d+)\s*,\s*(\d+)", text)
    out = {"interval": tuple(map(int, interval.groups())), "tracks": {}, "static": {}}
    for name in ("Rotation", "Color", "Intensity", "AmbColor", "AmbIntensity"):
        block = re.search(r"(?<!static )\b%s\s+\d+\s*{([^}]*(?:{[^}]*}[^}]*)*)}" % name, light)
        if block:
            keys = re.findall(r"(\d+)\s*:\s*{?\s*(%s(?:\s*,\s*%s)*)" % (number, number), block.group(1))
            smooth = "DontInterp" not in block.group(1)
            out["tracks"][name] = (smooth, [(int(t), [float(v) for v in values.split(",")]) for t, values in keys])
    for name, values in re.findall(r"static\s+(\w+)\s+{?\s*(%s(?:\s*,\s*%s)*)" % (number, number), light):
        out["static"][name] = [float(v) for v in values.split(",")]
    return out


def turned(q, by):
    """Quaternion `by` times q, both x y z w."""
    ax, ay, az, aw = by
    bx, by_, bz, bw = q
    return [aw * bx + ax * bw + ay * bz - az * by_, aw * by_ - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by_ - ay * bx + az * bw, aw * bw - ax * bx - ay * by_ - az * bz]


def unit(q):
    size = math.sqrt(sum(v * v for v in q)) or 1.0
    return [v / size for v in q]


def direction(q):
    x, y, z, w = q
    return 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)


def aim(q, azimuth, height):
    """q turned to an azimuth, and raised to an elevation when one is given (degrees)."""
    x, y, z = direction(unit(q))
    turn = math.radians(azimuth) - math.atan2(y, x)
    q = turned(unit(q), [0, 0, math.sin(turn / 2), math.cos(turn / 2)])
    if height is not None:
        x, y, z = direction(q)
        flat = math.hypot(x, y)
        if flat > 1e-6:
            tilt = math.atan2(z, flat) - math.radians(height)
            axis = [-y / flat, x / flat, 0]
            q = turned(q, [v * math.sin(tilt / 2) for v in axis] + [math.cos(tilt / 2)])
    return unit(q)


def elevation(q):
    x, y, z = direction(unit(q))
    return math.degrees(math.atan2(z, math.hypot(x, y)))


def dress(light, look, for_units):
    """What the mod's client does to a day and night for a look: more ambient light and shorter shadows in Versus, and
    units lit from one side by a fixed sun."""
    if look == "versus":
        for store in ("static",):
            light[store]["AmbIntensity"] = [light[store].get("AmbIntensity", [0.0])[0] + 0.04]
        if "AmbIntensity" in light["tracks"]:
            smooth, keys = light["tracks"]["AmbIntensity"]
            light["tracks"]["AmbIntensity"] = (smooth, [(t, [v[0] + 0.04]) for t, v in keys])
    if for_units and "Rotation" in light["tracks"]:
        smooth, keys = light["tracks"]["Rotation"]
        turned_keys = []
        for t, q in keys:
            now = elevation(q)
            height = 80 + (now - 80) * 20 / 50 if look == "versus" else None
            turned_keys.append((t, aim(q, 230 if look == "versus" else 60, height)))
        light["tracks"]["Rotation"] = (smooth, turned_keys)
    return light


def write_light(light):
    """The light as a model file of version 1800, which has the fields 3.0 added."""
    def track(tag, name, width):
        if name not in light["tracks"]:
            return b""
        smooth, keys = light["tracks"][name]
        data = tag + struct.pack("<IIi", len(keys), 1 if smooth else 0, -1)
        for t, values in keys:
            data += struct.pack("<i%df" % width, t, *(values + [0.0] * width)[:width])
        return data

    static = light["static"]
    one = lambda name, default: static.get(name, [default])[0]
    if "Rotation" in light["tracks"]:
        smooth, keys = light["tracks"]["Rotation"]
        light["tracks"]["Rotation"] = (smooth, [(t, unit(q)) for t, q in keys])
    rotation = track(b"KGRT", "Rotation", 4)
    node = struct.pack("<80sIii", b"Main_Key_Light", 0, -1, 0x200) + rotation
    node = struct.pack("<I", len(node) + 4) + node
    body = node + struct.pack("<II2f", 1, 0, one("AttenuationStart", 80), one("AttenuationEnd", 200))
    # A fixed colour is blue first in the text and red first in the binary; a moving one is blue first in both. The fixed
    # ambient colours are the game's own and were written red first.
    body += struct.pack("<3ff", *static.get("Color", [1, 1, 1])[::-1], one("Intensity", 1))
    body += struct.pack("<3ff", *static.get("AmbColor", [1, 1, 1]), one("AmbIntensity", 0))
    body += struct.pack("<f5f", one("ShadowIntensity", 0.35), 0, 0, one("QuadraticFalloff", 0.0005), one("LinearFalloff", 0),
                        one("Damping", 0.00001))
    body += track(b"KLAC", "Color", 3) + track(b"KLAI", "Intensity", 1) + track(b"KLBC", "AmbColor", 3) + track(b"KLBI", "AmbIntensity", 1)
    body = struct.pack("<I", len(body) + 4) + body
    chunk = lambda tag, data: tag + struct.pack("<I", len(data)) + data
    start, end = light["interval"]
    return (b"MDLX" + chunk(b"VERS", struct.pack("<I", 1800)) + chunk(b"MODL", struct.pack("<80s260x28xI", b"DayNight", 150)) +
            chunk(b"SEQS", struct.pack("<80s2IfIfI28x", b"Stand 1", start, end, 0, 0, 0, 0)) + chunk(b"LITE", body) +
            chunk(b"PIVT", struct.pack("<3f", 0, 0, 0)))


def day_and_night(root, client):
    """Every look's own lights for Reforged, and for Definitive when the client is there."""
    sets = [("_hd.w3mod:", root / "environment" / "dnc")]
    if client:
        sets = [("_hd.w3mod:", client / "dnc" / "dnc30-hd"), ("_de.w3mod:", client / "dnc" / "dnc30-de")]
    out = {}
    for graphics, folder in sets:
        for layer, look in LOOKS.items():
            for path in sorted(folder.rglob("*.mdl")):
                stem = path.relative_to(folder).as_posix().lower()[:-4]
                if stem.endswith("portrait"):
                    continue
                light = dress(read_mdl(path.read_text(encoding="utf-8", errors="replace")), look, stem.endswith("unit"))
                out[f"{graphics}{layer}environment/dnc/{stem}.mdx"] = write_light(light)
    if not out:
        fail("the package has no day and night models (environment/dnc)")
    return out


# --------------------------------------------------------------------------------------------------------- choosing

def cells(name, data):
    text = data.decode("utf-8", errors="replace")
    if name.endswith(".slk"):
        return re.findall(r'K"([^"\r\n]*)"', text)
    if "foliage" in name:
        return re.findall(r"[^\s,;=\"]+", text)
    return [part for line in re.findall(r"=([^\r\n]*)", text) for part in line.split(",")]


def choose(files, tables):
    """The files the game will ask for: those under its own names, and what they, the tables and the models name."""
    stems, folders = {}, {}
    for name in files:
        folder, _, base = name.rpartition("/")
        folders.setdefault(folder, []).append(name)
        stems.setdefault(name.rsplit(".", 1)[0], []).append(name)
    chosen, waiting = set(), [n for n in files if not VARIANTS.search(n)]
    for name, data in tables.items():
        for cell in set(cells(name, data)):
            cell = cell.strip().replace("\\", "/").lower().strip("/")
            if not cell or "/" not in cell:
                continue
            if cell in folders:
                waiting += folders[cell]
            cell = re.sub(r"\.(mdx|mdl|dds|tif|blp|tga)$", "", cell)
            folder, _, base = cell.rpartition("/")
            waiting += [n for n in folders.get(folder, ()) if n.rpartition("/")[2].startswith(base)]
    while waiting:
        name = waiting.pop()
        if name in chosen:
            continue
        chosen.add(name)
        if name.endswith(".mdx"):
            for found in NAMED.findall(files[name].read_bytes()):
                stem = found.decode("latin-1").replace("\\", "/").lower().rsplit(".", 1)[0]
                waiting += stems.get(stem, ())
    return chosen


# ---------------------------------------------------------------------------------------------------------- pictures

BLOCKS = {b"DXT1": 8, b"DXT3": 16, b"DXT5": 16, b"ATI2": 16}
DXGI = {70: b"DXT1", 71: b"DXT1", 72: b"DXT1", 73: b"DXT3", 74: b"DXT3", 75: b"DXT3", 76: b"DXT5", 77: b"DXT5",
        78: b"DXT5", 82: b"ATI2", 83: b"ATI2", 84: b"ATI2"}


def level_bytes(width, height, block):
    return max(1, (width + 3) // 4) * max(1, (height + 3) // 4) * block


def dds(width, height, code, levels):
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000
    head = struct.pack("<4s7I44x", b"DDS ", 124, flags, height, width, len(levels[0]), 0, len(levels))
    head += struct.pack("<2I4s5I", 32, 4, code, 0, 0, 0, 0, 0) + struct.pack("<5I", 0x401008, 0, 0, 0, 0)
    return head + b"".join(levels)


def painted(image, limit, normal):
    """A picture stored in blocks, with every smaller level."""
    from PIL import Image
    if image.mode not in ("RGB", "RGBA"):
        image = image.convert("RGBA" if "A" in image.getbands() or "transparency" in image.info else "RGB")
    if normal:
        image = image.convert("RGB")
    elif image.mode == "RGBA" and image.getchannel("A").getextrema() == (255, 255):
        image = image.convert("RGB")
    # Blocks are four texels wide, and a level is half of the one before.
    sides = [min(limit, 1 << max(2, round(math.log2(s)))) for s in image.size]
    if tuple(sides) != image.size:
        image = image.resize(sides, Image.Resampling.LANCZOS if min(sides) >= 4 else Image.Resampling.BOX)
    code, name = (b"ATI2", "BC5") if normal else (b"DXT5", "DXT5") if image.mode == "RGBA" else (b"DXT1", "DXT1")
    width, height = image.size
    levels = []
    while True:
        out = io.BytesIO()
        image.save(out, "DDS", pixel_format=name)
        size = level_bytes(*image.size, BLOCKS[code])
        levels.append(out.getvalue()[-size:])
        if image.size == (1, 1):
            return dds(width, height, code, levels)
        image = image.resize([max(1, s // 2) for s in image.size], Image.Resampling.BOX)


def unpacked(image):
    """A normal map with one direction in its transparency and its red full (some tools store them so): both in the open."""
    from PIL import Image
    if image.mode != "RGBA" or image.resize((1, 1), Image.Resampling.BOX).getpixel((0, 0))[0] < 250:
        return None
    _, green, blue, alpha = image.split()
    return Image.merge("RGB", (alpha, green, blue))


def named_alpha(data):
    """A TIFF whose fourth channel is only called an extra one, which Pillow leaves out: called transparency. The leaves of
    Ashenvale's, Felwood's and the ice trees are cut out by such a channel."""
    if data[:4] not in (b"II*\0", b"MM\0*"):
        return data
    order = "<" if data[:2] == b"II" else ">"
    at, = struct.unpack_from(order + "I", data, 4)
    for i in range(struct.unpack_from(order + "H", data, at)[0]):
        entry = at + 2 + 12 * i
        if struct.unpack_from(order + "HHI", data, entry) == (338, 3, 1):  # ExtraSamples, a short, one of them
            if struct.unpack_from(order + "H", data, entry + 8)[0] == 0:
                return data[:entry + 8] + struct.pack(order + "H", 2) + data[entry + 10:]
    return data


def picture(path, limit):
    """The file as this port reads it, None for one it cannot use: DXT blocks with levels, no side over the limit."""
    from PIL import Image, ImageFile
    Image.MAX_IMAGE_PIXELS = 1 << 28
    ImageFile.LOAD_TRUNCATED_IMAGES = False
    data = path.read_bytes()
    normal = path.stem.lower().endswith("_normal")
    if path.suffix.lower() == ".blp":
        return data if data[:3] == b"BLP" else None
    if not path.stem.lower().endswith("_orm"):  # there the fourth is the team colour's, and these things have no team
        data = named_alpha(data)
    if data[:4] == b"DDS ":
        if len(data) < 148:
            return None
        height, width = struct.unpack_from("<2I", data, 12)
        count, code, at = max(1, struct.unpack_from("<I", data, 28)[0]), data[84:88], 128
        if code == b"DX10":
            kind, _, misc, _ = struct.unpack_from("<4I", data, 128)
            if misc & 4:
                return data  # an environment map: read as it is
            code, at = DXGI.get(kind), 148
        block = BLOCKS.get(code)
        if normal and code == b"DXT5":
            with Image.open(io.BytesIO(data)) as image:
                plain = unpacked(image.convert("RGBA"))
            if plain:
                return painted(plain, limit, normal)
        if block and (count > 1 or max(width, height) <= 4):
            levels = []
            for i in range(count):
                w, h = max(1, width >> i), max(1, height >> i)
                size = level_bytes(w, h, block)
                if at + size > len(data):
                    break
                if max(w, h) <= limit or i + 1 == count:
                    levels.append((w, h, data[at:at + size]))
                at += size
            if levels:
                return dds(levels[0][0], levels[0][1], code, [level[2] for level in levels])
    try:
        with Image.open(io.BytesIO(data)) as image:
            image.load()
            return painted(image, limit, normal)
    except Exception as error:
        print(f"  left out {path.name}: {error}", file=sys.stderr)
        return None


# ----------------------------------------------------------------------------------------------------------- storing

def stored(data):
    """A file as the game's storage keeps one: a table of frames, each deflated when that saves a tenth."""
    frames = []
    for at in range(0, max(len(data), 1), FRAME):
        raw = data[at:at + FRAME]
        small = zlib.compress(raw, 9)
        frames.append((len(raw), b"Z" + small if len(small) < len(raw) * 0.9 else b"N" + raw))
    head = b"BLTE" + struct.pack(">I", 12 + 24 * len(frames)) + b"\x0f" + len(frames).to_bytes(3, "big")
    for size, frame in frames:
        head += struct.pack(">2I16x", len(frame), size)
    return bytes(SPAN) + head + b"".join(frame for _, frame in frames)


def prepare(job):
    name, path, limit = job
    path = Path(path)
    data = picture(path, limit) if path.suffix.lower() in PICTURES else path.read_bytes()
    if name.endswith(STAND_IN):
        name = name[:-len(STAND_IN)] + ".dds"
    if not data:
        return name, 0, b""
    return name, len(data), stored(data)


def definitive_trees(table, files):
    """The mod gives some trees new colours only, painted for Reforged's models. Definitive's are cut another way and keep
    the game's colours."""
    def own(match):
        row = match.group(0)
        model = re.search(rb"^file=([^\r\n]*)", row, re.M)
        stem = model.group(1).decode("latin-1").replace("\\", "/").lower() if model else ""
        if stem.endswith((".mdl", ".mdx")):
            stem = stem[:-4]
        if not stem or stem + ".mdx" in files or stem + "0.mdx" in files:
            return row
        row = re.sub(rb"^texFile=ReplaceableTextures/tree/\w+/", rb"texFile=ReplaceableTextures/", row, flags=re.M)
        return row.replace(b"felwoodcanopytree", b"FelwoodTree")  # the game has no picture of its own for it
    return re.sub(rb"^\[[^\]]+\].*?(?=^\[|\Z)", own, table, flags=re.M | re.S)


def stand_ins(chosen, files):
    """A tree's picture is asked for by its name alone, and what goes with it (_diffuse, _normal, _orm) is found by that
    file. The mod has only the latter, so the colours, made small, stand in for the former."""
    for name in sorted(chosen):
        stem = name.rsplit(".", 1)[0]
        if name.startswith("replaceabletextures/") and stem.endswith("_diffuse"):
            stem = stem[:-len("_diffuse")]
            if not any(stem + ending in files for ending in PICTURES):
                yield stem + STAND_IN, str(files[name]), 64


class Writer:
    def __init__(self, folder):
        self.folder, self.part, self.file, self.lines, self.known, self.total = folder, -1, None, [], {}, 0

    def add(self, name, size, data):
        key = hashlib.sha256(data).digest()
        if key not in self.known:
            if self.file is None or self.file.tell() + len(data) > PART:
                if self.file:
                    self.file.close()
                self.part += 1
                if self.part >= MAX_PARTS:
                    fail("too much for one folder: try a smaller --max-size")
                self.file = open(self.folder / f"data.{self.part:03}", "wb")
            self.known[key] = (len(data), self.file.tell(), self.part)
            self.file.write(data)
            self.total += len(data)
        self.lines.append("%s|%d|%d|%d|%d" % (name.replace("/", "\\"), size, *self.known[key]))

    def close(self, version):
        if self.file:
            self.file.close()
        # Last, so that a folder whose making was stopped is not read.
        text = "\n".join([f"{FORMAT} {version}", *sorted(self.lines), ""])
        (self.folder / "files.txt").write_bytes(text.encode("ascii", errors="replace"))


# ------------------------------------------------------------------------------------------------------------- main

def version_of(root):
    try:
        return re.sub(r"[^\w. -]", "", json.loads((root / "local-release.json").read_text(encoding="utf-8"))["displayVersion"])[:20]
    except (OSError, ValueError, KeyError, TypeError):
        return "unknown version"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package", nargs="+", type=Path, help="the full package (both halves of a .zip one), then the client")
    parser.add_argument("--out", type=Path, default=Path("quenching"), help="the folder to make (default: quenching)")
    parser.add_argument("--terrain", choices=TERRAINS, default="latest", help="the ground's pictures; all but latest need the client")
    parser.add_argument("--trees", choices=TREES, default="latest", help="other trees than the newest; without this the pack has those of 2018 too, for Lighter Trees")
    parser.add_argument("--max-size", type=int, default=4096, metavar="TEXELS", help="longest side of a picture (default: 4096, which keeps all of them whole)")
    options = parser.parse_args()
    try:
        from PIL import Image  # noqa: F401
    except ImportError:
        fail("needs Pillow: py -3 -m pip install Pillow")
    for path in options.package:
        if not path.exists():
            fail(f"no file {path}")
    if options.max_size < 256 or options.max_size & (options.max_size - 1):
        fail("--max-size is a power of two from 256 up")
    if options.out.exists() and any(p.name != "files.txt" and not re.fullmatch(r"data\.\d{3}", p.name) for p in options.out.iterdir()):
        fail(f"{options.out} has other files in it; name a new folder with --out")

    client = [p for p in options.package if re.match(r"QMC", p.name, re.I)]
    packages = [p for p in options.package if p not in client]
    if len(client) > 1 or not packages:
        fail("name the full package (QMF...), and the client (QMC...) if you want Definitive Edition")
    if options.terrain != "latest" and not client:
        fail("the tables of the other terrains are in the client: name it too")

    options.out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="quenching-", dir=options.out.resolve().parent) as temporary:
        work = Path(temporary)
        if len(packages) == 1 and packages[0].is_dir():
            root = find_root(packages[0])
        else:
            for package in packages:
                print(f"Unpacking {package.name} ...", flush=True)
                unpack(package, work / "package")
            root = find_root(work / "package")
        extra = client_files(client[0], work) if client else None

        files = {}
        for path in sorted(root.rglob("*")):
            name = path.relative_to(root).as_posix().lower()
            if path.is_file() and path.stat().st_size and not UNUSED.search(name) and name.isascii() and "|" not in name:
                files[name] = path
        # One picture under two endings is one name to the game; the packed one is kept.
        for name in [n for n in files if n.endswith((".tif", ".tga"))]:
            if any(name[:-4] + ending in files for ending in (".dds", ".blp")):
                del files[name]

        if options.terrain != "latest":
            for table in ("terrain", "clifftypes"):
                path = extra / "tile" / f"{table}{TERRAINS[options.terrain]}.slk"
                if not path.is_file():
                    fail(f"the client has no {path.name}")
                files[f"terrainart/{table}.slk"] = path
        tables = {name: files[name].read_bytes() for name in TABLES if name in files}
        trees = "units/destructableskin.txt"
        if trees in tables:
            d = TREES["2018" if options.trees == "latest" else options.trees]
            t = "t" + d[1:]

            def older(match):
                new = match.group(0).replace(b"d20", d.encode()).replace(b"t20", t.encode()).replace(b"-short", b"")
                stem = new.decode().replace("\\", "/").lower()
                return new if any(n.startswith(stem) for n in files) else match.group(0)
            table = re.sub(rb"Doodads/que/d20/[^\r\n,]+|ReplaceableTextures/tree/t20/[^\r\n,]+", older, tables[trees])
            tables[LIGHT + trees if options.trees == "latest" else trees] = table

        chosen = choose(files, tables)
        lights = day_and_night(root, extra)
        options.out.mkdir(exist_ok=True)
        for old in options.out.iterdir():
            old.unlink()
        writer = Writer(options.out)
        for layer in ("", LIGHT):
            if extra and layer + trees in tables:
                tables[f"{layer}_de.w3mod:{trees}"] = definitive_trees(tables[layer + trees], files)
        for name, data in {**lights, **tables}.items():
            writer.add(name, len(data), stored(data))
        jobs = [(("_hd.w3mod:" if REFORGED_ONLY.match(n) else "") + (n[:-4] + ".dds" if n.endswith((".tif", ".tga")) else n), str(files[n]), options.max_size)
                for n in sorted(chosen) if n not in tables] + list(stand_ins(chosen, files))
        print(f"Preparing {len(jobs)} files ...", flush=True)
        with ProcessPoolExecutor() as pool:
            for done, (name, size, data) in enumerate(pool.map(prepare, jobs, chunksize=4), 1):
                if size:
                    writer.add(name, size, data)
                if done % 250 == 0:
                    print(f"  {done} of {len(jobs)}, {writer.total >> 20} MB", flush=True)
        writer.close(version_of(root))
    print(f"Done: {options.out} has {len(writer.lines)} files in {writer.part + 1} data files, {writer.total >> 20} MB.")
    print("Copy the folder to switch/reforged-nx/quenching on the SD card, then turn the mod on under Quenching Mod in the main menu."
          + ("" if extra else "\nWithout the client it works in Reforged graphics only."))


if __name__ == "__main__":
    main()
