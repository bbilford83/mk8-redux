#!/bin/sh
# scripts/run-pc.sh [NAME=value ...]: starts the PC build; saves are in build/save. See docs for the settings.
cd "$(dirname "$0")/.." || exit 1
[ -x build/x64/mk8 ] || { echo "run-pc.sh: build/x64/mk8 is missing: scripts/compile.sh <game> pc" >&2; exit 1; }
mkdir -p build/save
exec env SPIRV=build/spirv "$@" build/x64/mk8 build/gen/image.bin build/content build/save
