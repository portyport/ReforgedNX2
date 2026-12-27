#!/usr/bin/env python3
"""Makes the pack that may be passed on: what setup.py makes, without any file that is Blizzard's own.

    python3 tools/quenching/share.py PROBE GAME PACK OUT --names LIST [--work FOLDER] [--edited]

PROBE is build/nx/casc_probe, GAME an installed Warcraft III, PACK a folder setup.py made with the client, LIST what
`casc_probe GAME list` printed. Each file of the pack is held against the game's:

  - a picture that is the game's in other colours becomes a line that names the game's file and the colours;
  - one that is the game's in places becomes a recipe: the mod's own blocks, and which of the game's go between them;
  - a model with the game's shapes becomes a recipe: which bytes of which of the game's files, which of their points
    stretched and how, and between them the few bytes the mod wrote. One with shapes that are neither the game's nor new
    is left out, or loses them when they are a small rest of it;
  - a table becomes the list of what the mod changes in it;
  - what is the mod's own stays.

With --edited, the pictures and models that the mod made out of Blizzard's go in as they are. What is still the game's own
file is only named, a model that a recipe makes to the byte is a recipe, and tables are the list of changes.

Needs Linux (fork) and nothing past Python 3.9. docs/nx/quenching.md#sharing has the measures and what came of them.
"""
import argparse
import math
import multiprocessing
import operator
import re
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import setup  # noqa: E402

PART = 45 << 20          # bytes of a data file: GitHub warns from 50 MB and refuses from 100
SAME_GROUND = 0.3        # mean likeness of a ground's plain tiles from which it is the game's; strangers reach 0.25
SAME_MEAN, SAME_PART = 0.6, 0.8  # of any other picture: all of it, or its likest quarter
SAME_NAME = 0.4          # all of one that has the name of the game's
SAME_COPY, SAME_COLOR = 0.98, 0.012  # likeness, and how far colours are apart, of a picture that nobody edited
SOME_PLANTS = 0.6        # the likest quarter of a plant's, which is then looked at cell by cell
SAME_BLOCKS = 0.5        # share of the blocks of a normal or an orm that are the game's, byte for byte
SAME_SHAPE = 0.9         # share of a part's points or texture points that one of the game's parts has too
SMALL_REST = 0.12        # share of a model's points that may be blanked
RUN = 16                 # bytes from which a recipe copies
CHUNK = 48               # bytes of a model that are not alike by chance
ONE = 1024               # CASC_TINT_ONE
SIDE = 12                # texels of a tile's inside that are compared
LIGHT = (0.299, 0.587, 0.114)  # how bright red, green and blue are
PLANTS = "environment\\foliage\\"
ENDINGS = ("_diffuse", "_normal", "_orm", "_emissive")
# Held against the game's by eye and by number: skies of the same name that share nothing (their likeness is -0.06).
# The grass has a frame, which is what an icon had in common with it.
OWN_WORK = re.compile(r"^environment\\(environmentmap\\lordaeronsummer\\(day|night)_ibl|foliage\\ashenvale\\grass\\foliage_av_grass_diffuse)\.dds$")
CELL = 8                 # blocks of a side of the cells in which a mixed picture is judged, at 128 blocks of height
SAME_CELL, ALSO_CELL = 0.35, 0.5  # likeness of a cell of the picture's main source, and of any other's: strangers reach 0.35
# The game's files a picture or a model may have been made from, past those of the same name.
SOURCES = re.compile(r"^war3\.w3mod:(_hd\.w3mod:|_de\.w3mod:)?(terrainart\\.*\.dds|replaceabletextures\\(splats|cliff|.*tree).*\.dds|"
                     r"_tilesets\\.*cliff.*\.dds|doodads\\terrain\\[^\\]*tree.*\.mdx|doodads\\[^\\]*\\plants\\.*\.mdx|environment\\foliage\\.*)$")
UNPROVEN = re.compile(r"^(units|buildings|doodads\\cinematic|replaceabletextures\\commandbuttons)")  # not held against every unit


def split(name):
    """'_hd.w3mod:units\\x.dds' as its layer and the rest."""
    layer, _, rest = name.rpartition(":")
    return layer + ":" if layer else "", rest


def material(name):
    """A picture's stem and which of its material it is."""
    stem = name.rsplit(".", 1)[0]
    for ending in ENDINGS:
        if stem.endswith(ending):
            return stem[:-len(ending)], ending
    return stem, ""


# ------------------------------------------------------------------------------------------------------- reading

def unstored(data):
    data = data[setup.SPAN:]
    at, = struct.unpack_from(">I", data, 4)
    out = b""
    for i in range(int.from_bytes(data[9:12], "big")):
        size, = struct.unpack_from(">I", data, 12 + 24 * i)
        frame = data[at:at + size]
        out += zlib.decompress(frame[1:]) if frame[:1] == b"Z" else frame[1:]
        at += size
    return out


def read_pack(folder):
    lines = (folder / "files.txt").read_text().split("\n")
    parts = {}
    files = {}
    for line in filter(None, lines[1:]):
        name, _, size, offset, part = line.split("|")
        if part not in parts:
            parts[part] = (folder / f"data.{int(part):03}").read_bytes()
        files[name] = parts[part][int(offset):int(offset) + int(size)]
    return lines[0][len(setup.FORMAT) + 1:], files


def read_game(probe, game, names, pack, work):
    """The game's files that count, by full name, from `work` when they are there already."""
    own = {split(n)[1] for n in pack}
    wanted = [n for n in names if n.startswith(("war3.w3mod:_hd.w3mod:", "war3.w3mod:_de.w3mod:")) and split(n)[1] in own or SOURCES.match(n)
              or n.startswith("war3.w3mod:") and n[11:] in own]
    work.mkdir(parents=True, exist_ok=True)

    def fetch(name):
        path = work / name.replace(":", "=").replace("\\", "__")
        if not path.exists():
            path.write_bytes(subprocess.run([probe, game, "cat", name], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False).stdout)
        return name[11:], path
    with ThreadPoolExecutor(20) as pool:
        return dict(pool.map(fetch, wanted))


# ------------------------------------------------------------------------------------------------------ pictures

def level(data, blocks):
    """The first level no higher than `blocks` blocks: its width and height in blocks, where it is, a block's bytes, the code."""
    if data[:4] != b"DDS " or data[84:88] not in setup.BLOCKS:
        return None
    height, width = struct.unpack_from("<2I", data, 12)
    code, at = data[84:88], 128
    for i in range(max(1, struct.unpack_from("<I", data, 28)[0])):
        w, h = max(1, (width >> i) + 3 >> 2), max(1, (height >> i) + 3 >> 2)
        if h <= blocks:
            break
        at += w * h * setup.BLOCKS[code]
    size = setup.BLOCKS[code]
    return (w, h, at, size, code) if at + w * h * size <= len(data) else None


def block_color(data, at, size):
    """The middle of a block's two colours, 0 to 1 each."""
    ends = struct.unpack_from("<2H", data, at + size - 8)
    return [sum((e >> shift & top) / top for e in ends) / 2 for shift, top in ((11, 31), (5, 63), (0, 31))]


def tiles(data):
    """What a picture looks like, without its colours and soft shades: four rows of tiles, each as a direction."""
    found = level(data, 64)
    if not found:
        return None
    w, h, start, size, code = found
    if w < 16 or h < 16:
        return None
    across, out = min(8, max(1, round(4 * w / h))), []
    for tile in range(4 * across):
        cy, cx = divmod(tile, across)
        grid = []
        for r in range(2, 2 + SIDE):
            for c in range(2, 2 + SIDE):
                at = start + ((cy * 16 + r) * h // 64 * w + (cx * 16 + c) * w // (16 * across)) * size
                grid.append((data[at] + data[at + 1]) / 2 if code == b"ATI2" else
                            sum(a * b for a, b in zip(block_color(data, at, size), (149, 302, 56))))
        rough = []
        for r in range(SIDE):
            for c in range(SIDE):
                near = [grid[y * SIDE + x] for y in range(max(0, r - 2), min(SIDE, r + 3)) for x in range(max(0, c - 2), min(SIDE, c + 3))]
                rough.append(grid[r * SIDE + c] - sum(near) / len(near))
        length = math.sqrt(sum(v * v for v in rough))
        out.append([v / length for v in rough] if length > 6 else None)
    return out if any(out) else None


def likeness(a, b, ground):
    """(all of it, its likest quarter), 1 for the same picture. A ground's left half is cut to the same edges everywhere."""
    if len(a) != len(b):
        return 0, 0
    marks = sorted(sum(map(operator.mul, x, y)) for i, (x, y) in enumerate(zip(a, b)) if x and y and not (ground and i % 8 < 4))
    if len(marks) < len(a) // 4:
        return 0, 0
    best = marks[-max(1, len(marks) // 4):]
    return sum(marks) / len(marks), sum(best) / len(best)


def tint(mine, theirs, alike):
    """The twelve numbers that bring the game's picture to the mod's colours."""
    samples = []
    for data in (mine, theirs):
        w, h, start, size, _ = level(data, 64)
        cells = [(r * h // 32, (32 + c) * w // 64 if w >= 2 * h else c * w // 32) for r in range(32) for c in range(32)]
        samples.append([block_color(data, start + (r * w + c) * size, size) for r, c in cells])
    return fitted(samples, alike)


def fitted(samples, alike):
    """The numbers for two lists of colours, wanted and had. Of pictures with the same drawing each colour is found from all
    three; of others the middle and the spread of each are brought together."""
    count, out = len(samples[0]), []
    for c in range(3):
        want = [s[c] for s in samples[0]]
        if alike:
            rows = [s + [1.0] for s in samples[1]]
            # Least squares, held a little to the channel's own.
            matrix = [[sum(r[i] * r[j] for r in rows) + (0.02 * count * 0.01 if i == j < 3 else 0) for j in range(4)] +
                      [sum(r[i] * w for r, w in zip(rows, want)) + (0.02 * count * 0.01 if i == c else 0)] for i in range(4)]
            row = solved(matrix)
        else:
            have = [s[c] for s in samples[1]]
            a, b = sum(want) / count, sum(have) / count
            spread = [math.sqrt(sum((v - m) ** 2 for v in values) / count) for values, m in ((want, a), (have, b))]
            gain = min(3.0, spread[0] / max(spread[1], 0.004))
            row = [0.0, 0.0, 0.0, a - gain * b]
            row[c] = gain
        out += [max(-8 * ONE, min(8 * ONE, round(v * ONE))) for v in row]
    return out


def solved(matrix):
    """Four unknowns from four rows of five."""
    for i in range(4):
        pivot = max(range(i, 4), key=lambda r: abs(matrix[r][i]))
        matrix[i], matrix[pivot] = matrix[pivot], matrix[i]
        for r in range(4):
            if r != i:
                f = matrix[r][i] / matrix[i][i]
                matrix[r] = [x - f * y for x, y in zip(matrix[r], matrix[i])]
    return [matrix[i][4] / matrix[i][i] for i in range(4)]


def nearly(samples, numbers):
    """The whole picture's numbers, moved as far as a cell's own colours ask for: mostly in how light and which hue it is."""
    rows, out = [s + [1.0] for s in samples[1]], []
    square = [[sum(r[i] * r[j] for r in rows) + (0.5 if i == j else 0) for j in range(4)] for i in range(4)]
    for c in range(3):
        old = [v / ONE for v in numbers[4 * c:4 * c + 4]]
        off = [w[c] - sum(a * b for a, b in zip(old, r)) for w, r in zip(samples[0], rows)]
        more = solved([square[i] + [sum(r[i] * o for r, o in zip(rows, off))] for i in range(4)])
        out += [max(-8 * ONE, min(8 * ONE, round((a + b) * ONE))) for a, b in zip(old, more)]
    return out


def shaded(patches):
    """The numbers for a drawing that is not the same: only its light and shade, as strong as the mod's within a cell, in the
    mod's hue. Its own hues would come out as specks. `patches` has the two lists of colours of each cell."""
    sums, spread, count = [[0.0] * 3, [0.0] * 3], [0.0, 0.0], 0
    for patch in patches:
        count += len(patch[0])
        for side, colors in enumerate(patch):
            light = [sum(map(operator.mul, LIGHT, v)) for v in colors]
            middle = sum(light) / len(light)
            spread[side] += sum((v - middle) ** 2 for v in light)
            for c in range(3):
                sums[side][c] += sum(v[c] for v in colors)
    want, have = ([v / count for v in side] for side in sums)
    lit, was = (max(0.02, sum(map(operator.mul, LIGHT, v))) for v in (want, have))
    gain, out = min(3.0, math.sqrt(spread[0] / max(spread[1], 1e-6))), []
    for c in range(3):
        slope = gain * want[c] / lit
        out += [round(slope * v * ONE) for v in LIGHT] + [max(-8 * ONE, min(8 * ONE, round((want[c] - slope * was) * ONE)))]
    return out


def cells(data):
    """The level with 128 rows of blocks in cells of 8 by 8: each cell's drawing as a direction, None for a plain one."""
    found = level(data, 128)
    if not found or found[0] < CELL or found[1] < CELL or found[4] == b"ATI2":
        return None
    w, h, start, size, _ = found
    light = [sum(a * b for a, b in zip(block_color(data, start + i * size, size), (149, 302, 56))) for i in range(w * h)]
    out = []
    for y in range(0, h, CELL):
        for x in range(0, w, CELL):
            rough = []
            for r in range(y, y + CELL):
                for c in range(x, x + CELL):
                    near = [light[j * w + i] for j in range(max(0, r - 2), min(h, r + 3)) for i in range(max(0, c - 2), min(w, c + 3))]
                    rough.append(light[r * w + c] - sum(near) / len(near))
            length = math.sqrt(sum(v * v for v in rough))
            out.append([v / length for v in rough] if length > 3 else None)
    return w // CELL, h // CELL, out


def levels(data):
    """(width, height, where) of each level, in blocks."""
    height, width = struct.unpack_from("<2I", data, 12)
    size, at, out = setup.BLOCKS[data[84:88]], 128, []
    for i in range(max(1, struct.unpack_from("<I", data, 28)[0])):
        w, h = max(1, (width >> i) + 3 >> 2), max(1, (height >> i) + 3 >> 2)
        if at + w * h * size > len(data):
            break
        out.append((w, h, at))
        at += w * h * size
    return out


def shrunk(data, width):
    """The picture without the levels wider than `width` blocks."""
    out, size = bytearray(data[:128]), setup.BLOCKS[data[84:88]]
    left = [v for v in levels(data) if v[0] <= width]
    if not left:
        return None
    drop = len(levels(data)) - len(left)
    height, wide = struct.unpack_from("<2I", data, 12)
    struct.pack_into("<2I", out, 12, height >> drop, wide >> drop)
    struct.pack_into("<I", out, 28, len(left))
    return bytes(out) + data[left[0][2]:left[-1][2] + left[-1][0] * left[-1][1] * size]


def mixture(mine, sources, grid, across, down, numbers):
    """The recipe of a picture whose cells are the mod's (0) or the n-th source's, each in its colours if there are numbers."""
    size, steps, runs = setup.BLOCKS[mine[84:88]], [struct.pack("<BI", 0, 128) + mine[:128]], []
    theirs = [{(w, h): at for w, h, at in levels(data)} for _, data in sources]
    for w, h, at in levels(mine):
        for y in range(h):
            row = [(2 * y + 1) * down // (2 * h) * across + (2 * x + 1) * across // (2 * w) for x in range(w)]
            row = [(grid[i], numbers and numbers[i]) for i in row]
            x = 0
            while x < w:
                end = next((i for i in range(x, w) if row[i] != row[x]), w)
                who, colors = row[x]
                where = (at if who == 0 else theirs[who - 1].get((w, h), -1)) + (y * w + x) * size
                if who and (w, h) not in theirs[who - 1]:
                    who, where = 0, at + (y * w + x) * size  # the last levels, of a texel or two
                if who == 0:
                    colors = None
                if runs and runs[-1][0] == who and runs[-1][3] == colors and runs[-1][1] + runs[-1][2] * size == where:
                    runs[-1][2] += end - x
                else:
                    runs.append([who, where, end - x, colors])
                x = end
    for who, where, count, colors in runs:
        if who == 0:
            steps.append(struct.pack("<BI", 0, count * size) + mine[where:where + count * size])
        elif colors:
            steps.append(struct.pack("<BBB2xII12h", 3, who - 1, size, where, count, *colors))
        else:
            steps.append(struct.pack("<BB3xII", 1, who - 1, where, count * size))
    head = b"OWWR" + bytes([len(sources)]) + b"".join(struct.pack("<I", len(s)) + n.encode() + b"\0" for n, s in sources)
    return head + b"".join(steps)


def with_alpha(data):
    """A DXT1 picture as DXT5: a hole is alpha 0, and what lay half way between two colours is a third off."""
    out = bytearray(data[:128])
    out[84:88] = b"DXT5"
    clear = {}
    for at in range(128, len(data) - 7, 8):
        a, b, texels = struct.unpack_from("<2HI", data, at)
        holes, alpha = 0, 0
        if a <= b:
            holes = texels & texels >> 1 & 0x55555555
            if holes not in clear:
                clear[holes] = sum((holes >> 2 * i & 1) << 3 * i for i in range(16))
            alpha = clear[holes]
            texels &= ~(holes * 3)
        out += struct.pack("<2B", 255, 0) + alpha.to_bytes(6, "little") + struct.pack("<2HI", a, b, texels)
    return bytes(out)


def together(found, across):
    """The cells that have two neighbours among them: one alone is alike by chance."""
    return {i for i in found if sum(j in found for r in (-across, 0, across) for d in (-1, 0, 1)
                                    if (j := i + r + d) != i and 0 <= i % across + d < across) >= 2}


def mix(item):
    """(name, recipe and size, which cells are whose, the sources) of a picture that is the game's in places only."""
    name, main = item
    mine, first = PICTURES[name], GAME[main].read_bytes()
    code, ground, folder = first[84:88], split(name)[1].startswith("t20\\"), split(name)[1].split("\\")[0]
    cliff = ground or "\\cliff\\" in name  # nothing in it is the mod's own but the colours
    if code == b"DXT5" and mine[84:88] == b"DXT1" and not cliff:
        mine = with_alpha(mine)
    if code not in (b"DXT1", b"DXT5") or mine[84:88] != code and not cliff:
        return name, f"{mine[84:88]} from {code}"
    if levels(first)[0][0] < levels(mine)[0][0]:
        mine = shrunk(mine, levels(first)[0][0])
    looks = cells(mine) if mine else None
    if not looks or main not in GAME_CELLS:
        return name, "no cells"
    across, down, drawn = looks
    grid, sources, marks = [0] * len(drawn), [], {}
    for other, (wide, high, theirs) in GAME_CELLS.items():
        if (wide, high) == (across, down) and (other == main or folder != "environment" and not cliff and GAME_CODES[other] == code and
                                               material(other)[1] == "_diffuse" and split(other)[1].startswith(folder)):
            marks[other] = [sum(map(operator.mul, a, b)) if a and b else 0.0 for a, b in zip(drawn, theirs)]
    if main not in marks:
        return name, "other shape"
    while marks and len(sources) < 6:
        # The one that has the most of what is left, the picture's main source before all others.
        gains = {n: [i for i, m in enumerate(ms) if not grid[i] and m > (SAME_CELL if n == main and folder != "environment" else ALSO_CELL)] for n, ms in marks.items()}
        other = main if main in marks else max(gains, key=lambda n: len(gains[n]))
        found, likes = together(set(gains[other]), across), marks.pop(other)
        if len(found) < 4:
            if other == main:
                continue
            break
        sources.append(other)
        for i in found:
            grid[i] = len(sources)
        # What lies between two of its cells, and is a little like it, is its too.
        for i, m in enumerate(likes):
            near = [i - across, i + across] + [i - 1] * (i % across > 0) + [i + 1] * (i % across < across - 1)
            if not grid[i] and (m > 0.12 or drawn[i] is None) and sum(0 <= j < len(grid) and j in found for j in near) >= 2:
                grid[i] = len(sources)
    if not sources and not ground:
        return name, "nothing alike"
    if ground:  # the edges at its left are another ground's colour
        sources, grid = [main], [1] * len(grid)
    elif cliff:  # its ground was painted from other pictures of the game's: all of it is made from the cliff, in two tints
        sources.append(sources[0])
        grid = [g or 2 for g in grid]
    used, numbers = [(n, GAME[n].read_bytes()) for n in sources], [None] * len(grid)
    w, h, start, size, _ = level(mine, 128)
    own, block = mine, setup.BLOCKS[code]
    for who, (_, data) in enumerate(used, 1):
        at = level(data, 128)[2]

        def colors(places, at=at, data=data):
            return [[block_color(d, s + i * z, z) for i in places] for d, s, z in ((mine, start, size), (data, at, block))]
        patches = {}
        for i in range(len(grid)):
            if grid[i] == who:
                y, x = (v * CELL for v in divmod(i, across))
                patches[i] = colors([r * w + c for r in range(y, y + CELL) for c in range(x, x + CELL)])
        if not patches:
            continue
        if cliff and (who == 2 or ground):
            most = shaded(patches.values())
        else:
            most = fitted([sum((p[side][::3] for p in patches.values()), []) for side in (0, 1)], True)
        for i, patch in patches.items():
            numbers[i] = nearly(patch, most)
    if cliff:
        own = first if levels(first)[0][0] <= levels(mine)[0][0] else shrunk(first, levels(mine)[0][0])
    return name, (mixture(own, used, grid, across, down, numbers), len(own)), grid, across, down, sources


def follow(steps, files, size):
    """What common/casc_borrow.inc makes of a recipe, but for the colours. For checking what was written."""
    at = 5
    for _ in range(steps[4]):
        at = steps.index(b"\0", at + 4) + 1
    out = bytearray()
    while at < len(steps):
        kind, file = steps[at], steps[at + 1]
        if kind == 0:
            count, = struct.unpack_from("<I", steps, at + 1)
            out += steps[at + 5:at + 5 + count]
            at += 5 + count
            continue
        offset, count = struct.unpack_from("<2I", steps, at + 5)
        if kind == 2:
            numbers = struct.unpack_from("<6f", steps, at + 13)
            for p in struct.iter_unpack("<3f", files[file][offset:offset + 12 * count]):
                out += struct.pack("<3f", *(v * numbers[2 * i] + numbers[2 * i + 1] for i, v in enumerate(p)))
        else:
            out += files[file][offset:offset + count * (steps[at + 2] if kind == 3 else 1)]
        at += 13 if kind == 1 else 37
    if len(out) != size:
        setup.fail(f"a recipe makes {len(out)} bytes in place of {size}")
    return bytes(out)


def judge(name):
    """Which of the game's pictures this one is: (its name or None, how like all of it, how like a quarter)."""
    look, ending = LOOKS_OF[name], material(name)[1]
    rest = split(name)[1]
    if not look:
        return name, None, 0, 0
    ground, best = rest.startswith("t20\\"), (0, 0, None)
    for other, theirs in GAME_LOOKS.items():
        if material(other)[1] == ending or not ending or not material(other)[1]:
            mean, part = likeness(look, theirs, ground)
            mark = mean if ground else max(mean / SAME_MEAN, part / SAME_PART)
            if (mark, split(other)[1] == rest) > best[:2]:
                best = (mark, split(other)[1] == rest, other, mean, part)
    if best[2] is None:
        return name, None, 0, 0
    copied = best[0] >= (SAME_GROUND if ground else 1)
    if not ground and split(best[2])[1].rsplit("\\", 1)[1] == rest.rsplit("\\", 1)[1] and best[3] >= SAME_NAME:
        copied = True
    if rest.startswith(PLANTS) and split(best[2])[1].startswith(PLANTS) and best[4] >= SOME_PLANTS:
        copied = True
    return name, best[2] if copied else None, best[3], best[4]


def sample(data):
    """Up to 512 blocks of a picture, from the same places in every picture of its size and code."""
    found = level(data, 64)
    if not found:
        return None
    w, h, start, size, code = found
    return (w, h, code), [data[start + i * size:start + (i + 1) * size] for i in range(0, w * h, max(1, w * h // 512))]


def game_sample(path):
    return sample(path.read_bytes())


def twin(name):
    """The game's normal or orm with the most of this one's blocks, None when that is less than half of them."""
    kind, mine = sample(PICTURES[name]) or (None, [])
    best = max(((sum(a == b for a, b in zip(mine, theirs[1])), n) for n, theirs in GAME_SAMPLES.items() if theirs and theirs[0] == kind),
               default=(0, None))
    return name, best[1] if len(set(mine)) > 16 and best[0] >= SAME_BLOCKS * len(mine) else None


# -------------------------------------------------------------------------------------------------------- models

def parts_of(data):
    """A model's parts: where each is, its length, its number of points, the points, its texture points."""
    out, at = [], 4
    while at + 8 <= len(data):
        tag, size = data[at:at + 4], struct.unpack_from("<I", data, at + 4)[0]
        if tag == b"GEOS":
            here = at + 8
            while here < at + 8 + size:
                length, = struct.unpack_from("<I", data, here)
                count, = struct.unpack_from("<I", data, here + 8)
                points = {tuple(round(v, 1) for v in p) for p in struct.iter_unpack("<3f", data[here + 12:here + 12 + 12 * count])}
                found = data.find(b"UVBS", here + 12 + 12 * count, here + length)
                texture = set()
                if found > 0:
                    many, = struct.unpack_from("<I", data, found + 4)
                    texture = {tuple(round(v, 3) for v in p) for p in struct.iter_unpack("<2f", data[found + 8:found + 8 + 8 * many])}
                out.append((here, length, count, points, texture))
                here += length
        at += 8 + size
    return out


def blanked(data, start, length):
    """The model with a part whose every point is at the middle. What refers to it by number still finds it."""
    data, at = bytearray(data), start + 4
    widths = {b"VRTX": 12, b"NRMS": 12, b"PVTX": 2, b"UVBS": 8, b"TANG": 16, b"SKIN": 1}
    for tag, width in widths.items():
        at = data.find(tag, start + 4, start + length)
        while at >= 0:
            size = struct.unpack_from("<I", data, at + 4)[0] * width
            if at + 8 + size > start + length:
                break
            data[at + 8:at + 8 + size] = (b"\0\0\0\0\xff\0\0\0" * (size // 8 + 1))[:size] if tag == b"SKIN" else bytes(size)
            at = data.find(tag, at + 8 + size, start + length)
    return bytes(data)


def raw_part(data, part):
    """The bytes of a part's points and of its texture points, and where the points are."""
    start, length, count = part[:3]
    at = start + 12
    found = data.find(b"UVBS", at + 12 * count, start + length)
    many = struct.unpack_from("<I", data, found + 4)[0] if found > 0 else 0
    return data[at:at + 12 * count], data[found + 8:found + 8 + 8 * many] if found > 0 else b"", at


def stretch(mine, theirs):
    """(factor, addition) for x, y and z that bring the game's points to the mod's, None when nothing does."""
    out = []
    for axis in range(3):
        want = [p[axis] for p in struct.iter_unpack("<3f", mine)]
        have = [p[axis] for p in struct.iter_unpack("<3f", theirs)]
        a, b = sum(want) / len(want), sum(have) / len(have)
        spread = sum((v - b) ** 2 for v in have)
        factor = sum((x - a) * (y - b) for x, y in zip(want, have)) / spread if spread > 1e-6 else 1.0
        if max(abs(x - factor * y - (a - factor * b)) for x, y in zip(want, have)) > 0.02:
            return None
        out += [factor, a - factor * b]
    return out


def recipe(data, sources, stretched):
    """The steps of common/casc_borrow.inc that make `data` from the game's files, and how many bytes are its own.
    `stretched` has {where: (source, its offset, points, numbers)}."""
    places = {}
    for number, (_, source) in enumerate(sources):
        for at in range(0, len(source) - RUN + 1):
            places.setdefault(source[at:at + RUN], (number, at))
    steps, own, at, total = b"", bytearray(), 0, 0

    def flush():
        nonlocal steps, total
        if own:
            steps += struct.pack("<BI", 0, len(own)) + own
            total += len(own)
            own.clear()
    ends = sorted(stretched)
    while at < len(data):
        if at in stretched:
            flush()
            number, offset, points, numbers = stretched[at]
            steps += struct.pack("<BB3xII6f", 2, number, offset, points, *numbers)
            at += 12 * points
            continue
        stop = next((e for e in ends if e > at), len(data))
        found = places.get(data[at:at + RUN]) if at + RUN <= stop else None
        if not found:
            own.append(data[at])
            at += 1
            continue
        flush()
        number, start = found
        source, size = sources[number][1], RUN
        while at + size < stop and start + size < len(source) and data[at + size] == source[start + size]:
            size += 1
        steps += struct.pack("<BB3xII", 1, number, start, size)
        at += size
    flush()
    head = b"OWWR" + bytes([len(sources)]) + b"".join(struct.pack("<I", len(s)) + n.encode() + b"\0" for n, s in sources)
    return head + steps, total


def chunks(data, step):
    """The model's stretches of bytes that say something, by hash: no zeros, no counting up."""
    for at in range(0, len(data) - CHUNK, step):
        chunk = data[at:at + CHUNK]
        if len(set(chunk)) > 13 and len({chunk[i:i + 8] for i in range(0, CHUNK, 8)}) > 4:
            yield hash(chunk)


def game_runs(item):
    """(the game's model, {ours: how many of its stretches it has})"""
    found = {}
    for mark in set(chunks(item[1].read_bytes(), 4)) & CHUNKS.keys():
        for name in CHUNKS[mark]:
            found[name] = found.get(name, 0) + 1
    return item[0], found


def judge_model(name):
    """(what became of it, the model or its recipe): all the mod's own, made from the game's, or left out."""
    data, base = MODELS[name], split(name)[1]
    parts, blank, taken, stretched, sources, fits = parts_of(data), [], 0, {}, [], []
    for part in parts:
        start, length, count, points, texture = part
        theirs = [g for g in GAME_PARTS if len(points) > 8 and (
            len(points & g[0]) >= SAME_SHAPE * len(points) or len(texture) > 8 and len(texture & g[1]) >= SAME_SHAPE * len(texture))]
        if not theirs:
            continue
        mine, painted, at = raw_part(data, part)
        # The game's file of the same name before others, so that few are read.
        for _, _, source, raw, where in sorted((g for g in theirs if g[3][1] == painted and len(g[3][0]) == len(mine)),
                                               key=lambda g: (g[2] not in sources, split(g[2])[1] != base, g[2])):
            numbers = stretch(mine, raw[0])
            if numbers:
                if source not in sources:
                    sources.append(source)
                fits.append((at, source, where, count, numbers, mine == raw[0]))
                break
        else:
            blank.append((start, length))
            taken += count
    total = sum(p[2] for p in parts)
    if not total or taken > SMALL_REST * total:
        return name, "out", None
    for start, length in blank:
        data = blanked(data, start, length)
    if not fits and not RUNS.get(name):
        return name, "part" if blank else "own", data
    sources += [n for n in RUNS.get(name, []) if n not in sources]
    if len(sources) < 200:
        sources += [n for n in ("_hd.w3mod:" + base, base) if n in GAME_MODELS and n not in sources][:1]
    files = [(n, GAME_MODELS[n].read_bytes()) for n in sources]
    for at, source, where, count, numbers, same in fits:
        if not same:
            stretched[at] = (sources.index(source), where, count, numbers)
    made, own = recipe(data, files, stretched)
    return name, f"made {own} of {len(data)}", (made, len(data))


def game_model(item):
    name, path = item
    data = path.read_bytes()
    try:
        return [(p[3], p[4], name, raw_part(data, p)[:2], raw_part(data, p)[2]) for p in parts_of(data)]
    except (struct.error, IndexError):
        return []


# -------------------------------------------------------------------------------------------------------- tables

def read_slk(text):
    rows, x, y = {}, 0, 0
    for line in text.splitlines():
        if line.startswith("C;"):
            head, value = line.partition(";K")[::2]
            for field in head.split(";")[1:]:
                x, y = (int(field[1:]) if field[:1] == "X" else x), (int(field[1:]) if field[:1] == "Y" else y)
            rows.setdefault(y, {})[x] = value.strip('"')
    names = rows.pop(1)
    return {row[1]: {names.get(x, ""): v for x, v in row.items()} for row in rows.values() if row.get(1)}


def read_profile(text):
    sections, section = {}, None
    for line in map(str.strip, text.lstrip("\ufeff").splitlines()):
        if line.startswith("[") and "]" in line:
            section = sections.setdefault(line[1:line.index("]")], {})
        elif section is not None and "=" in line and not line.startswith("/"):
            key, value = line.split("=", 1)
            section[key] = value
    return sections


def is_path(value):
    return "/" in value or "\\" in value or value.lower().endswith(".mdl")


def changes(name, mine, theirs, there):
    """What the mod's table has otherwise, as a profile. `there` tells whether the files a row would name can be had."""
    read = read_slk if name.endswith(".slk") else read_profile
    mine, theirs, out = read(mine), read(theirs), []
    for key, row in mine.items():
        old = theirs.get(key, {})
        new = {column: value for column, value in row.items() if old.get(column) != value and column}
        if "foliage" in name and "Model" in row:
            # Lists side by side: a model that is not shared leaves all of them.
            models = [m.strip() for m in row["Model"].split(",") if m.strip()]
            keep = [i for i, model in enumerate(models) if there("model", model)]
            if len(keep) < len(models):
                new = {} if not keep else {c: ",".join(v.split(",")[i] for i in keep if i < len(v.split(","))) for c, v in row.items()}
        elif name.endswith("terrain.slk") or name.endswith("ubersplatdata.slk"):
            if ("dir" in new or "Dir" in new or "file" in new) and not there("picture", f"{row.get('dir') or row.get('Dir')}\\{row.get('file')}"):
                new = {}
        elif name.endswith("clifftypes.slk"):
            if not there("picture", f"{row.get('texDir')}\\{row.get('texFile')}"):
                new = {}
        elif "destructable" in name:
            if "file" in new and not there("model", new["file"]):
                new = {c: v for c, v in new.items() if not is_path(v)}  # its colours were painted for that model
            new = {c: v for c, v in new.items() if not c.lower().startswith("texfile") or there("picture", v)}
        if new:
            out.append("\n".join([f"[{key}]", *(f"{c}={v}" for c, v in new.items())]))
    return "\n".join(out) + "\n" if out else ""


# ---------------------------------------------------------------------------------------------------------- main

def prepare_models(left, game):
    """What judge_model reads."""
    global MODELS, GAME_PARTS, GAME_MODELS, CHUNKS, RUNS
    fork = multiprocessing.get_context("fork")
    MODELS = {n: d for n, d in left.items() if n.endswith(".mdx")}
    GAME_MODELS = {n: p for n, p in game.items() if n.endswith(".mdx")}
    with fork.Pool() as pool:
        GAME_PARTS = [p for found in pool.imap_unordered(game_model, GAME_MODELS.items(), 8) for p in found]
    # What else they share with the game's: bones, moves and the like, byte for byte.
    CHUNKS, runs = {}, {}
    for name, data in MODELS.items():
        for mark in set(chunks(data, CHUNK)):
            CHUNKS.setdefault(mark, []).append(name)
    with fork.Pool() as pool:
        for other, found in pool.imap_unordered(game_runs, GAME_MODELS.items(), 8):
            for name, count in found.items():
                runs.setdefault(name, []).append((count, other))
    RUNS = {name: [n for _, n in sorted(found, key=lambda f: (-f[0], f[1]))[:4]] for name, found in runs.items()}


def begun(files, game):
    """(what is stored whatever else, what is to be judged): pictures and models that are not a copy of the game's by their name."""
    plain = {name: data for name, data in files.items() if not name.endswith((".slk", ".txt"))}
    out = {name: data for name, data in plain.items() if "environment\\dnc\\" in name}  # written by setup.py itself
    copies = {n for n, d in plain.items() if any((p := game.get(l + split(n)[1])) and p.stat().st_size == len(d) and p.read_bytes() == d
                                                 for l in ("_hd.w3mod:", "_de.w3mod:", ""))}
    return out, {n: d for n, d in plain.items() if n not in copies and n not in out}


def tops(data):
    """What each level of a picture is, but for small ones: the same picture stored with other levels has some of them."""
    if data[:4] != b"DDS " or data[84:88] not in setup.BLOCKS:
        return []
    size = setup.BLOCKS[data[84:88]]
    return [(w, h, data[84:88], zlib.crc32(d), zlib.adler32(d)) for w, h, at in levels(data) if w * h >= 64 for d in (data[at:at + w * h * size],)]


def game_tops(path):
    return tops(path.read_bytes())


def unedited(mine, theirs, mean):
    """Whether a picture is the game's, only compressed once more: the same drawing in the same colours, and no larger."""
    if mean < SAME_COPY or level(theirs, 1 << 20)[0] < level(mine, 1 << 20)[0]:
        return False
    colors = []
    for data in (mine, theirs):
        w, h, start, size, _ = level(data, 64)
        colors.append([block_color(data, start + (r * h // 32 * w + c * w // 32) * size, size) for r in range(32) for c in range(32)])
    return sum(abs(a - b) for x, y in zip(*colors) for a, b in zip(x, y)) / 3072 < SAME_COLOR


def share_edited(files, game, report):
    """As share(), but only what is still the game's own is left to the game."""
    global LOOKS_OF, GAME_LOOKS
    fork, (out, left) = multiprocessing.get_context("fork"), begun(files, game)
    pictures = {n: d for n, d in left.items() if n.endswith(".dds")}
    game_pictures = [n for n in game if n.endswith(".dds")]
    with fork.Pool() as pool:
        LOOKS_OF = dict(zip(pictures, pool.map(tiles, pictures.values(), 8)))
        GAME_LOOKS = {n: look for n, look in zip(game_pictures, pool.map(game_look, [game[n] for n in game_pictures], 16)) if look}
        stored = {top: n for n, found in zip(game_pictures, pool.map(game_tops, [game[n] for n in game_pictures], 16)) for top in found}
    with fork.Pool() as pool:
        verdicts = {n: rest for n, *rest in pool.imap_unordered(judge, pictures, 2)}
    for name, data in pictures.items():
        source, mean, _ = verdicts[name]
        same = next((stored[top] for top in tops(data)[:1] if top in stored), None)
        if not same and source and material(name)[1] in ("_diffuse", "", "_emissive") and unedited(data, game[source].read_bytes(), mean):
            same = source
        out[name] = (same, None) if same else data
        report.append(f"copy {name} = {same}" if same else f"whole {name}")

    prepare_models(left, game)
    with fork.Pool() as pool:
        for name, fate, made in pool.imap_unordered(judge_model, MODELS, 4):
            out[name] = MODELS[name]
            if fate.startswith("made"):
                at, sources = 5, []
                for _ in range(made[0][4]):
                    end = made[0].index(b"\0", at + 4)
                    sources.append(GAME_MODELS[made[0][at + 4:end].decode()].read_bytes())
                    at = end + 1
                if follow(made[0], sources, made[1]) == MODELS[name]:
                    out[name] = made
            report.append(f"{fate if isinstance(out[name], tuple) else 'whole'} {name}")
    for name in left:
        if name not in out:
            out[name] = left[name]
            report.append(f"whole {name}")
    return out


def share(files, game, report):
    """name -> bytes to store, (the game's file, tint or None), or (a recipe, the size of what it makes)."""
    global LOOKS_OF, GAME_LOOKS, GAME_CELLS, GAME_CODES, GAME_SAMPLES, GAME, PICTURES
    fork, (out, left) = multiprocessing.get_context("fork"), begun(files, game)

    pictures = {n: d for n, d in left.items() if n.endswith(".dds")}
    game_pictures = [n for n in game if n.endswith(".dds")]
    with fork.Pool() as pool:
        LOOKS_OF = dict(zip(pictures, pool.map(tiles, pictures.values(), 8)))
        looks = pool.map(game_look, [game[n] for n in game_pictures], 16)
    GAME_LOOKS = {n: look for n, look in zip(game_pictures, looks) if look}
    with fork.Pool() as pool:
        verdicts = {n: rest for n, *rest in pool.imap_unordered(judge, pictures, 2)}
    for name in pictures:
        if OWN_WORK.match(split(name)[1]):
            verdicts[name] = (None, 0, 0)

    # Those that are the game's in places, or in colours that are not the same all over.
    GAME, PICTURES, mixed, whose = game, pictures, {}, {}
    places = {n: v[0] for n, v in verdicts.items() if v[0] and v[1] < 0.8 and material(n)[1] in ("_diffuse", "") and
              re.match(r"(t20|replaceabletextures\\(?!commandbuttons)|environment\\foliage)", split(n)[1])}
    near = [n for n in GAME_LOOKS if re.match(r"(replaceabletextures\\(?!commandbuttons)|environment\\foliage)", split(n)[1])]
    near += [n for n in set(places.values()) if n not in near]
    with fork.Pool() as pool:
        found = pool.map(game_cells, [game[n] for n in near], 4)
    GAME_CELLS = {n: c for n, (c, _) in zip(near, found) if c}
    GAME_CODES = {n: code for n, (_, code) in zip(near, found)}
    with fork.Pool() as pool:
        for name, made, *rest in pool.imap_unordered(mix, places.items(), 1):
            if isinstance(made, str):
                report.append(f"whole {name}: {made}")
                if max(verdicts[name][1] / SAME_MEAN, verdicts[name][2] / SAME_PART) < 1 and split(name)[1].startswith(PLANTS):
                    verdicts[name] = (None, *verdicts[name][1:])
            else:
                mixed[name], whose[material(name)[0]] = made, rest
                follow(made[0], [game[n].read_bytes() for n in rest[3]], made[1])

    surfaces = [n for n in GAME_LOOKS if material(n)[1] in ("_normal", "_orm")]
    with fork.Pool() as pool:
        GAME_SAMPLES = dict(zip(surfaces, pool.map(game_sample, [game[n] for n in surfaces], 8)))
    with fork.Pool() as pool:
        twins = dict(pool.imap_unordered(twin, [n for n in pictures if material(n)[1] in ("_normal", "_orm")], 4))

    # The colours decide: the rest of a material follows the picture it was drawn with.
    tinted = {}
    for name in sorted(pictures, key=lambda n: ENDINGS.index(material(n)[1]) if material(n)[1] else 9):
        stem, ending = material(name)
        source, mean, part = verdicts[name]
        lead = tinted.get(stem) or tinted.get(split(stem)[1])
        if name in mixed:
            out[name], tinted[stem] = mixed[name], (source, None)
            grid, across, down, sources = whose[stem]
            report.append(f"mixed {name} = {', '.join(sources)} own {grid.count(0)} of {len(grid)}")
            continue
        if twins.get(name):
            out[name] = (twins[name], None)
            report.append(f"twin {name} = {twins[name]}")
            continue
        if ending in ("_normal", "_orm") and stem in whose and 0 in whose[stem][0]:
            # The same cells as in the colours.
            grid, across, down, sources = whose[stem]
            names = [material(n)[0] + ending + ".dds" for n in sources]
            data = [(n, game[n].read_bytes()) for n in names if n in game]
            mine = pictures[name]
            if len(data) == len(names) and all(d[84:88] == mine[84:88] and d[84:88] in setup.BLOCKS for _, d in data):
                mine = shrunk(mine, min(levels(d)[0][0] for _, d in data)) or mine
                out[name] = (mixture(mine, data, grid, across, down, None), len(mine))
                follow(out[name][0], [d for _, d in data], len(mine))
                report.append(f"mixed {name}")
                continue
        if ending in ("_normal", "_orm") and lead:
            source = material(lead[0])[0] + ending + ".dds"
            if source in game:
                out[name] = (source, None)
            continue
        if ending == "" and lead:
            out[name] = lead  # a stand-in (setup.stand_ins)
            continue
        if source is None or split(name)[1].startswith("replaceabletextures\\commandbuttons") and mean < SAME_MEAN:
            flat = pictures[name][84:88] in setup.BLOCKS  # nothing is drawn in it
            if split(name)[1].startswith("replaceabletextures\\commandbuttons"):
                report.append(f"out icon {name}")
            elif LOOKS_OF[name] or flat or OWN_WORK.match(split(name)[1]) or stem + "_diffuse.dds" in out or ending in ("_normal", "_orm") and stem + "_diffuse.dds" in out:
                out[name] = pictures[name]
            else:
                report.append(f"out plain {name}")
            continue
        theirs = game[source].read_bytes()
        numbers = tint(pictures[name], theirs, mean > 0.8) if ending in ("_diffuse", "", "_emissive") and theirs[84:88] != b"ATI2" else None
        out[name] = (source, numbers)
        if ending == "_diffuse":
            tinted[stem] = out[name]
        report.append(f"game {name} = {source} {mean:.2f} {part:.2f}")

    prepare_models(left, game)
    with fork.Pool() as pool:
        for name, fate, data in pool.imap_unordered(judge_model, [n for n in MODELS if not UNPROVEN.match(split(n)[1])], 4):
            if data:
                out[name] = data
                report.append(f"{fate} {name}")
    for name in left:
        if name not in out:
            report.append(f"out {name}")
    return out


def game_look(path):
    return tiles(path.read_bytes())


def game_cells(path):
    data = path.read_bytes()
    return cells(data), data[84:88]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("probe", type=Path)
    parser.add_argument("game", type=Path)
    parser.add_argument("pack", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--names", type=Path, required=True)
    parser.add_argument("--work", type=Path, default=Path("build/quenching-game"))
    parser.add_argument("--edited", action="store_true", help="take the mod's edits of Blizzard's pictures and models as they are")
    options = parser.parse_args()
    names = [line.split("\t")[-1].strip().lower() for line in options.names.read_text(encoding="utf-8", errors="replace").splitlines()]
    known = {split(n)[1] for n in names}
    version, stored = read_pack(options.pack)
    files = {name: unstored(data) for name, data in stored.items()}
    game = read_game(options.probe, options.game, names, files, options.work)
    report = []
    out = (share_edited if options.edited else share)(files, game, report)

    have = {split(n)[1] for n in out} | known

    def there(kind, value):
        value = re.sub(r"\.(mdx|mdl|dds|blp|tga|tif)$", "", value.replace("/", "\\").lower())
        ends = (".mdx", "0.mdx") if kind == "model" else (".dds", "_diffuse.dds", ".blp", ".tga", ".tif")
        if kind == "model":  # one left out of several shapes would be a tree that is not to be seen
            shape = re.compile(re.escape(value) + r"\d+\.mdx")
            if any(shape.fullmatch(split(n)[1]) and split(n)[1] not in have for n in files):
                return False
        return any(value + end in have for end in ends)
    tables = {}
    for name in files:
        base = split(name)[1]
        if name.endswith((".slk", ".txt")) and base in game:
            text = changes(base, files[name].decode("utf-8", "replace"), game[base].read_bytes().decode("utf-8", "replace"), there)
            if text:
                tables[name + ".changes"] = text.encode()

    # What nothing asks for any more: the pictures of a model that is not here, or of a table's row that is not.
    named = b"\n".join([*tables.values(), *(files[n] for n in out if n.endswith(".mdx"))])
    named = named.decode("latin-1").replace("/", "\\").lower()
    asked = set(re.findall(r"[a-z0-9_ .()'\\-]+", named))
    stems = {re.sub(r"\.(tif|dds|tga|blp)$", "", a) for a in asked}
    stems |= {f"{r.get('dir')}\\{r.get('file')}".lower() for r in read_slk(files["terrainart\\terrain.slk"].decode("utf-8", "replace")).values() if f"dir={r.get('dir')}".encode() in tables.get("terrainart\\terrain.slk.changes", b"")}
    stems |= {f"{r.get('texDir')}\\{r.get('texFile')}".lower() for r in read_slk(files["terrainart\\clifftypes.slk"].decode("utf-8", "replace")).values()}
    for name in sorted(out):
        base = split(name)[1]
        stem = re.sub(r"blight$", "", material(base)[0])
        if base.endswith(".dds") and base not in known and not {stem, material(base)[0], base[:-4]} & stems and not base.startswith("textures\\"):
            report.append(f"unused {name}")
            del out[name]

    options.out.mkdir(parents=True, exist_ok=True)
    if any(p.name != "files.txt" and not re.fullmatch(r"data\.\d{3}", p.name) for p in options.out.iterdir()):
        setup.fail(f"{options.out} has other files in it")
    for old in options.out.iterdir():
        old.unlink()
    setup.PART = PART
    writer = setup.Writer(options.out)
    for name, data in sorted({**out, **tables}.items()):
        if isinstance(data, bytes):
            writer.add(name, len(data), setup.stored(data))
        elif isinstance(data[0], bytes):
            writer.add(name, data[1], setup.stored(data[0]))
            writer.lines[-1] += f"|{len(data[0])}"
        else:
            writer.lines.append(f"{name}|={data[0]}" + ("|" + " ".join(map(str, data[1])) if data[1] else ""))
    writer.close(version)
    (options.work / "report.txt").write_text("\n".join(sorted(report)) + "\n")
    made = sum(isinstance(d, tuple) and isinstance(d[0], bytes) for d in out.values())
    borrowed = sum(not isinstance(d, bytes) for d in out.values())
    print(f"{len(out) - borrowed} files of the mod's own, {borrowed - made} of the game's named, {made} recipes, {len(tables)} tables' changes: "
          f"{writer.total >> 20} MB in {writer.part + 1} parts. {options.work / 'report.txt'} tells what became of the rest.")


if __name__ == "__main__":
    main()
