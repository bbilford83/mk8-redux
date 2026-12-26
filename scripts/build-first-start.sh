#!/bin/bash
# scripts/build-first-start.sh [pc]: tools/first-start.c, which gets the player's game ready on the handheld, static:
# build/first-start, or build/first-start-pc for the kit's window. Needs aarch64-linux-gnu-gcc for the first.
set -euo pipefail
cd "$(dirname "$0")/.."
cross=aarch64-linux-gnu- out=build/first-start
[ "${1:-}" != pc ] || { cross='' out=build/first-start-pc; }
mkdir -p build
"${cross}gcc" -O2 -static -std=gnu11 -Wall -Wextra -Wno-type-limits -ffile-prefix-map="$PWD=." -Iruntime -o "$out.part" tools/first-start.c -lm -pthread
"${cross}strip" "$out.part"; mv "$out.part" "$out"
