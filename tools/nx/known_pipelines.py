#!/usr/bin/env python3
"""Merges files written with BZ_VK_RECORD into renderer/vk/vk_known.inc, the pipelines compiled ahead of the first game.

    known_pipelines.py [--fresh] RECORD...

--fresh forgets the old list: use it when shaders were added or reordered, and record every scene again.
"""
import argparse
from pathlib import Path

LIST = Path(__file__).resolve().parents[2] / "renderer/vk/vk_known.inc"


def merge(texts):
    """The different entries of the texts, in a fixed order."""
    return sorted({line.strip() for text in texts for line in text.splitlines() if line.strip().startswith('{ "')})


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fresh", action="store_true")
    parser.add_argument("records", nargs="+", type=Path)
    args = parser.parse_args()
    texts = [path.read_text() for path in args.records]
    if not args.fresh and LIST.exists():
        texts.append(LIST.read_text())
    lines = merge(texts)
    LIST.write_text("/* Written by tools/nx/known_pipelines.py. */\n" + "".join(line + "\n" for line in lines))
    print("{}: {} pipelines".format(LIST.name, len(lines)))


if __name__ == "__main__":
    main()
