#!/bin/bash
# scripts/test.sh <game> [starts]: the translator's tests, every kind of instruction against PowerPC run by QEMU, the
# mesh code, the handhelds' pads, the first start's screens, then that many starts of the PC build into a race (5), without a window. Needs clang,
# lld, qemu-user-static and gcc-aarch64-linux-gnu. Run scripts/compile.sh <game> pc first. LOOK=1: with the picture drawn
# (Vulkan), hidden.
set -euo pipefail
cd "$(dirname "$0")/.."
[ $# -ge 1 ] || { sed -n '2,5s/^# \{0,1\}//p' "$0"; exit 2; }
rpx=$(find -L "$1" -maxdepth 4 -path '*/code/Turbo.rpx' | head -1); [ -n "$rpx" ] || { echo "test.sh: no code/Turbo.rpx in $1" >&2; exit 1; }
cargo test -q --release --locked --offline
cargo build -q --release --locked --offline
mkdir -p build/cpu
target/release/mk8-redux text "$rpx" build/cpu/text.bin
python3 tests/cpu/run.py
gcc -O2 tests/gpu/simplify.c -lm -o build/simplify-test
build/simplify-test
gcc -O2 -Iruntime -Ibuild/gen tests/handheld/pads.c -lm -pthread -o build/pads-test
build/pads-test
python3 tests/first-start.py
bad=0
for i in $(seq "${2:-5}"); do
    rm -rf build/test-save; mkdir -p build/test-save
    if [ -n "${LOOK:-}" ]; then how="HIDDEN=1 VULKAN=libvulkan.so.1 SPIRV=build/spirv SCALE=0.5"; else how="HEADLESS=1 SOUND=0"; fi
    code=0; env $how SOUND=0 AUTO=1 MASH=1 FRAME_CAP=60 SECONDS_MAX=66 build/x64/mk8 build/gen/image.bin build/content build/test-save > build/test.log 2>&1 || code=$?
    faults=$(grep -a -c 'signal\|bad guest\|bad display\|damaged' build/test.log || true) stood=$(grep -a -c 's: *0\.0 fps' build/test.log || true)
    echo "start $i: exit $code, faults $faults, stood still $stood, $(grep -a '^@' build/test.log | tail -1 | cut -c1-70)"
    [ "$code$faults$stood" = 000 ] || { bad=$((bad + 1)); cp build/test.log "build/test.bad$i.log"; }
done
[ $bad = 0 ] || { echo "$bad starts failed: build/test.bad*.log"; exit 1; }
echo "all passed"
