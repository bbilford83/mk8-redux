#!/bin/bash
# scripts/android/build.sh [out dir]: the Android app, build/mk8-redux-android-<version>.apk, in a container (podman) that has
# the NDK, the SDK's build tools and Rust. None of the game is in it. After scripts/compile.sh <game> engine, whose list of
# the game's functions it needs (build/gen), and scripts/fetch.sh glslang windows (SPIRV-Tools' sources).
#   KEYSTORE=<file>      signs with this key, its password in KEYSTORE_PASS. Android only updates an app with the same key, so
#                        keep it. Without: a test key made in build/android/, for trying things out only.
#   ANDROID_IMAGE=name   another container image than mk8-redux-android, which scripts/android/Containerfile makes once (1 GB
#                        of downloads): podman build -t mk8-redux-android scripts/android
#   JOBS=n               compile jobs at once
set -euo pipefail
cd "$(dirname "$0")/../.."
stop() { echo "build.sh: $*" >&2; exit 1; }
out=$(realpath -m "${1:-build}") image=${ANDROID_IMAGE:-localhost/mk8-redux-android}
podman image exists "$image" || stop "no container image $image: podman build -t mk8-redux-android scripts/android"
[ -f build/gen/code.h ] || stop "build/gen is missing: scripts/compile.sh <game> engine"
mkdir -p "$out" build/android/cargo
[ -z "${KEYSTORE:-}" ] || [ -f "$KEYSTORE" ] || stop "$KEYSTORE isn't there"
key=${KEYSTORE:-build/android/test.keystore}
# the packages come from cargo's cache on this PC: scripts/fetch.sh crates
export CARGO_HOME=${CARGO_HOME:-$HOME/.cargo}
podman run --rm --network none --userns=keep-id -v "$PWD:/src" -v "$out:/out" -v "$(realpath "$(dirname "$key")"):/keys" -v "$CARGO_HOME/registry:/src/build/android/cargo/registry" -w /src \
    -e HOME=/tmp -e JOBS="${JOBS:-$(nproc)}" -e CARGO_HOME=/src/build/android/cargo -e CARGO_NET_OFFLINE=true -e CARGO_TARGET_DIR=/src/build/android/target -e KEYSTORE_PASS="${KEYSTORE_PASS:-android}" \
    "$image" bash scripts/android/inside.sh /out "/keys/$(basename "$key")"
