#!/bin/bash
# Unpack the host build and test dependencies into ~/reforged-nx-deps without root (apt-get download + dpkg -x).
# With root, installing the same packages with apt-get works too and needs no tools/nx/env.sh.
set -euo pipefail
out="${1:-$HOME/reforged-nx-deps}"
packages="libsdl2-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev libgl-dev
 libegl-dev libgles-dev libgles2-mesa-dev libjpeg-dev zlib1g-dev libwayland-dev libwayland-bin pkg-config ccache
 xvfb xauth glslang-tools spirv-tools libvulkan-dev libepoxy-dev python3-pil"
mkdir -p "$out/debs" "$out/root"
cd "$out/debs"
# shellcheck disable=SC2086
apt-get install -s --no-install-recommends $packages | awk '/^Inst/{print $2}' | sort -u >../packages.txt
xargs -r apt-get download <../packages.txt
for deb in *.deb; do dpkg -x "$deb" ../root; done
# A -dev package's lib*.so points at a runtime library that may be installed system-wide and so was not downloaded.
lib=usr/lib/x86_64-linux-gnu
find "$out/root/$lib" -maxdepth 1 -xtype l | while read -r link; do
	target="$(basename "$(readlink "$link")")"
	if [ -e "/$lib/$target" ]; then ln -sfn "/$lib/$target" "$link"; else echo "dangling: $link -> $target" >&2; fi
done
