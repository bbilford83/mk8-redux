#!/bin/bash
# scripts/build-driver.sh: the handheld's Vulkan driver, Mesa's PanVK with driver/patches, to build/driver/out.
# Needs what scripts/fetch.sh driver brings, or your own copies: MESA=<mali-panvk clone>, MESON=<folder>, ZIG=<folder>.
# HOSTTOOLS=<folder>: mesa_clc, vtn_bindgen2 and panfrost_compile built before. DRIVER_IMAGE=name: another image.
# Takes some 2 GB in build/driver. Downloads nothing.
set -euo pipefail
cd "$(dirname "$0")/.."
stop() { echo "build-driver.sh: $*" >&2; exit 1; }
own_meson=${MESON:-} own_zig=${ZIG:-}
. driver/versions
want_zig=$ZIG d=$PWD/build/driver jobs=${JOBS:-$(nproc)} image=${DRIVER_IMAGE:-localhost/mk8-redux-driver}
mesa=$(realpath -m "${MESA:-$d/mesa}") meson=$(realpath -m "${own_meson:-$d/meson}") zig=$(realpath -m "${own_zig:-$d/zig}")
command -v podman > /dev/null || stop "podman is missing"
podman image exists "$image" || stop "no container image $image: scripts/fetch.sh driver"
[ -f "$meson/meson.py" ] && [ -x "$zig/zig" ] && [ -d "$mesa/.git" ] || stop "Mesa, Meson or zig is missing: scripts/fetch.sh driver"
[ "$("$zig/zig" version)" = "$want_zig" ] || stop "$zig isn't zig $want_zig"
git -C "$mesa" cat-file -e "$MESA_COMMIT" 2> /dev/null || stop "$mesa doesn't have commit $MESA_COMMIT"

# A clean copy with the patches in order; built again from scratch only when they change.
key=$(cat driver/versions driver/patches/*.patch | sha256sum | cut -c1-64)
mkdir -p "$d"
if [ "$(cat "$d/key" 2> /dev/null)" != "$key" ]; then
    rm -rf "$d/src" "$d/src-host" "$d/build" "$d/build-host" "$d/hosttools" "$d/key"
    tree() {   # <folder> <patch>...
        local to=$1; shift
        mkdir -p "$to"
        git -C "$mesa" archive "$MESA_COMMIT" | tar -x -C "$to"
        for lib in expat libdrm zlib; do
            [ -n "$(ls -d "$mesa"/subprojects/$lib-* 2> /dev/null)" ] || stop "$mesa/subprojects lacks $lib: scripts/fetch.sh driver"
            cp -r "$mesa"/subprojects/$lib-* "$to/subprojects/"
        done
        for p; do patch -s -N -p1 -d "$to" < "$p" || stop "$p doesn't apply"; done
    }
    tree "$d/src/mali-panvk" driver/patches/*.patch
    # Mesa's tools for this PC hold its shader compiler and make the driver's own small shaders (copying, clearing).
    # In the driver that was tested they were built before patch 02 changed that compiler, so here as well.
    [ -n "${HOSTTOOLS:-}" ] || tree "$d/src-host/mali-panvk" driver/patches/01-*.patch
    echo "$key" > "$d/key"
fi
tools=()
[ -z "${HOSTTOOLS:-}" ] || tools=(-v "$(realpath "$HOSTTOOLS"):/w/hosttools:ro")
mkdir -p "$d/out" "$d/hosttools"
cp driver/inside.sh "$d/inside.sh"
# The driver keys its shader cache on this number. Change driver/cache-id when a patch changes the shaders
# it makes; leave it when it doesn't, and caches made before stay good.
podman run --rm --network none --userns=keep-id -v "$d:/w" "${tools[@]}" -v "$zig:/zig:ro" -v "$meson:/meson:ro" \
    -e PANVK_ID="$(cat driver/cache-id)" -e JOBS="$jobs" -e SOURCE_DATE_EPOCH=0 "$image" nice bash /w/inside.sh
sha256sum "$d/out/libvulkan_panfrost.so"
