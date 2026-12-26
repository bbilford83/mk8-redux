#!/bin/bash
# scripts/kit.sh: bin/ for scripts/build.sh and the kit's window, from what is built: the folder for the handhelds
# (scripts/package.sh, which says what it needs and takes the same variables) and the same programs for this PC:
#   PC_REDUX=build/engine/mk8-redux-pc   scripts/compile.sh <game> engine
#   PC_SHADERS=build/makeshaders-pc      scripts/build-makeshaders.sh pc
#   PC_FIRST=build/first-start-pc        scripts/build-first-start.sh pc
set -euo pipefail
cd "$(dirname "$0")/.."
redux=${PC_REDUX:-build/engine/mk8-redux-pc} shaders=${PC_SHADERS:-build/makeshaders-pc} first=${PC_FIRST:-build/first-start-pc}
for f in "$redux" "$shaders" "$first"; do [ -s "$f" ] || { echo "kit.sh: $f is missing" >&2; exit 1; }; done
rm -rf ./bin.new; scripts/package.sh bin.new
mkdir bin.new/pc
cp "$redux" bin.new/pc/mk8-redux; cp "$shaders" bin.new/pc/makeshaders; cp "$first" bin.new/pc/first-start
chmod 755 bin.new/pc/*
rm -rf ./bin; mv bin.new bin
echo "bin/ is there; scripts/build.sh <game> uses it, and bin/*.zip is the release's for the handhelds"
