#!/bin/bash
# Builds and runs the platform layer's checks on a PC, with a stand-in for libounce (host/switch.h).
set -euo pipefail
cd "$(dirname "$0")/../../.."
if [ -f tools/nx/env.sh ]; then source tools/nx/env.sh; fi
out=build/switch2-tests
rm -rf "$out" && mkdir -p "$out/files"
wrap=$(printf -- '-Wl,--wrap=%s ' fopen open close fstat fsync rename)
# shellcheck disable=SC2086
${CC:-gcc} -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Iport/switch2/tests/host $(pkg-config --cflags sdl2 2>/dev/null) ${CPPFLAGS:-} ${CFLAGS:-} \
	port/switch2/tests/test_platform.c -o "$out/test_platform" $wrap -lpthread -lm
ASAN_OPTIONS=detect_leaks=0 "$out/test_platform" "$out/files"
