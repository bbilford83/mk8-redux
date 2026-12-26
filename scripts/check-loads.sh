#!/bin/bash
# scripts/check-loads.sh [folder]: whether what is in build/rgds loads on a system with an old C library: every symbol
# bound against glibc 2.27, ARM64 under QEMU. After Pocket Native's check of the same name. SDL, EGL and OpenGL ES are the
# handheld's own, so the build's stand-ins are used for them. Needs qemu-user-static and the build's container image.
set -uo pipefail
cd "$(dirname "$0")/.."
f=$(realpath "${1:-build/rgds}") image=${IMAGE:-localhost/mk8-redux-build} q=$(command -v qemu-aarch64-static) || { echo "check-loads.sh: qemu-aarch64-static is missing" >&2; exit 1; }
stubs=$PWD/build/$(basename "$f").o bad=0
for b in mk8 vk/libvulkan_panfrost.so; do
    [ -f "$f/$b" ] || { echo "FAIL $b isn't there"; bad=1; continue; }
    out=$(podman run --rm --network none -v "$f:/f:ro" -v "$stubs:/stubs:ro" -v "$q:/qemu:ro" "$image" \
        /qemu -L /usr/aarch64-linux-gnu -E LD_TRACE_LOADED_OBJECTS=1 -E LD_WARN=yes -E LD_BIND_NOW=yes -E LD_LIBRARY_PATH=/stubs \
        /usr/aarch64-linux-gnu/lib/ld-linux-aarch64.so.1 "/f/$b" 2>&1)
    n=$(echo "$out" | grep -c '=>')
    if [ "$n" = 0 ] || echo "$out" | grep -qiE "not found|undefined symbol|error"; then echo "FAIL $b: $(echo "$out" | head -5)"; bad=1
    else echo "$b: loads, $n libraries, asks for $(readelf -V "$f/$b" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"; fi
done
if [ -f "$f/glslangValidator" ]; then   # on the oldest processor, the A35: makes one shader
    t=$(mktemp -d); printf '#version 450\nlayout(location=0) out vec4 c; void main() { c = vec4(1); }\n' > "$t/a.frag"
    if "$q" -cpu cortex-a35 "$f/glslangValidator" -V --quiet -o "$t/a.spv" "$t/a.frag" && [ -s "$t/a.spv" ]; then echo "glslangValidator: makes a shader"; else echo "FAIL glslangValidator"; bad=1; fi
    rm -rf "${t:?}"
fi
exit $bad
