#!/bin/bash
# Mirror this checkout into the WSL filesystem, where builds are many times faster than on /mnt/c. build/ stays there.
# Usage: tools/nx/sync.sh [destination]   (default: the checkout's own name in ~)
set -euo pipefail
src="$(cd "$(dirname "$0")/../.." && pwd)"
dst="${1:-$HOME/$(basename "$src")}"
mkdir -p "$dst"
rsync -a --delete --exclude=/build --exclude=/.wc3data --exclude=/screenshots "$src/" "$dst/"
