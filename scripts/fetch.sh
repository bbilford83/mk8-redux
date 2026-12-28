#!/bin/bash
# scripts/fetch.sh <what>...: downloads what a build needs besides the game, after asking. YES=1 doesn't ask.
#   crates     the translator's Rust packages, under 1 MB (crates.io)
#   container  an image with the ARM64 cross compiler, for scripts/compile.sh ... rgds or r36s (Docker Hub, Ubuntu)
#   driver     Mesa's Vulkan driver (GitHub), Meson (PyPI), zig (ziglang.org), three libraries of Mesa's and
#              an image with its build tools (Docker Hub, Ubuntu; 4 GB once unpacked)
#   glslang    the shader compiler for the handheld (GitHub)
#   windows    what the kit for Windows makes its shaders smaller with (GitHub), and zig to build it
# Every file is checked against a checksum or a commit; the images' packages are whatever Ubuntu has now.
set -euo pipefail
cd "$(dirname "$0")/.."
[ $# -gt 0 ] || { sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 2; }
for what; do case $what in crates|container|driver|glslang|windows) ;; *) echo "fetch.sh: unknown: $what" >&2; exit 2 ;; esac; done
if [ -z "${YES:-}" ]; then
    read -r -p "Download: $*? [y/N] " answer
    [[ $answer = [yY]* ]] || { echo "nothing downloaded"; exit 1; }
fi
. driver/versions
get() {   # <file> <address> <sha256>
    mkdir -p build/dl
    [ -f "build/dl/$1" ] || { curl -fSL "$2" -o "build/dl/$1.part" && mv "build/dl/$1.part" "build/dl/$1"; }
    echo "$3  build/dl/$1" | sha256sum -c --quiet - || { rm -f "build/dl/$1"; echo "fetch.sh: $1 isn't the file it should be" >&2; exit 1; }
}
clone() {   # <folder> <address> <commit>
    [ ! -d "$1" ] || return 0
    rm -rf "$1.part"; git init -q "$1.part"
    git -C "$1.part" fetch -q --depth 1 "$2" "$3"
    git -C "$1.part" checkout -q "$3"
    mv "$1.part" "$1"
}
zig() {
    mkdir -p build/driver
    get "zig-linux-x86_64-$ZIG.tar.xz" "$ZIG_URL" "$ZIG_SHA256"
    [ -d build/driver/zig ] || { tar -xJf "build/dl/zig-linux-x86_64-$ZIG.tar.xz" -C build/driver; mv "build/driver/zig-linux-x86_64-$ZIG" build/driver/zig; }
}
for what; do case $what in
crates) cargo fetch --locked ;;
container) podman build -t localhost/mk8-redux-build -f scripts/Containerfile scripts ;;
driver)
    mkdir -p build/driver
    get "meson-$MESON.tar.gz" "$MESON_URL" "$MESON_SHA256"
    [ -d build/driver/meson ] || { tar -xzf "build/dl/meson-$MESON.tar.gz" -C build/driver; mv "build/driver/meson-$MESON" build/driver/meson; }
    zig
    clone build/driver/mesa "$MESA_URL" "$MESA_COMMIT"
    (cd build/driver/mesa && python3 ../meson/meson.py subprojects download expat libdrm zlib)
    podman image exists localhost/mk8-redux-driver || podman build -t localhost/mk8-redux-driver driver ;;
glslang) clone build/glslang/src "$GLSLANG_URL" "$GLSLANG_COMMIT"
    podman image exists localhost/mk8-redux-driver || podman build -t localhost/mk8-redux-driver driver ;;
windows) zig
    clone build/spirv-tools/src "$SPIRV_TOOLS_URL" "$SPIRV_TOOLS_COMMIT"
    clone build/spirv-tools/src/external/spirv-headers "$SPIRV_HEADERS_URL" "$SPIRV_HEADERS_COMMIT" ;;
esac; done
