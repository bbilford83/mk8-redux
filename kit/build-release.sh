#!/bin/bash
# kit/build-release.sh <out dir> [all|linux|windows]: the kit's window, carrying the kit
# (bin/ and what starts it), as a program, for Linux also as an AppImage. That one is built in the handhelds' image,
# whose old C library runs on most systems: IMAGE names another than
# mk8-redux-kit. The one for Windows is cross built with MinGW, WINDOWS_IMAGE names another than
# mk8-redux-kit-windows; scripts/build-makeshaders.sh windows comes before it. APPIMAGE names an AppImage to take the
# opening program from, appimagetool is downloaded without it.
# APK is the Android app from scripts/android/build.sh, signed with the release key: it goes with the rest.
# CARGO_HOME can be a folder with the window's packages in it already.
set -euo pipefail
out="$(realpath -m "${1:?usage: kit/build-release.sh <out dir>}")"
platform="${2:-all}"
case "$platform" in all|linux|windows) ;; *) echo "unknown platform: $platform (use all, linux or windows)" >&2; exit 2 ;; esac
repo="$(cd "$(dirname "$0")/.." && pwd)"
version=$(sed -n 's/^version = "\(.*\)"$/\1/p' "$repo/Cargo.toml" | head -1)
[ "$version" = "$(sed -n 's/^version = "\(.*\)"$/\1/p' "$repo/kit/Cargo.toml" | head -1)" ] || { echo "the kit has another version than $version"; exit 1; }
image="${IMAGE:-localhost/mk8-redux-kit}"
work="$out/.work"
mkdir -p "$work"
[ -f "$repo/bin/pc/first-start" ] || { echo "scripts/kit.sh comes first"; exit 1; }
[ "$(cat "$repo/bin/MK8 Redux/engine/VERSION")" = "$version" ] || { echo "bin/ has another version than $version"; exit 1; }
cargo="${CARGO_HOME:-$work/cargo}"; mkdir -p "$cargo"
# run <image> <target folder> <command>
run() { podman run --rm --userns=keep-id -v "$repo:/src:ro" -v "$work:/work" -v "$cargo:/cargo" -e CARGO_HOME=/cargo -e HOME=/work -e CARGO_TARGET_DIR="/work/$2" \
    -e MK8_REDUX_KIT_PACK=/work/kit.pack -e RUSTFLAGS="--remap-path-prefix=/cargo=cargo --remap-path-prefix=/src=mk8-redux" "$1" sh -ec "$3"; }
# pack <files>: the kit as the window carries it
pack() { tar -C "$kit" -cf - "$@" | python3 -c '
import struct, sys, tarfile, zlib
pack = bytearray()
with tarfile.open(fileobj=sys.stdin.buffer, mode="r|") as kit:
    for item in kit:
        if item.isfile():
            name, data = item.name.encode(), kit.extractfile(item).read()
            pack += struct.pack("<I", len(name)) + name + struct.pack("<IQ", item.mode, len(data)) + data
open(sys.argv[1], "wb").write(zlib.compress(pack, 9))' "$work/kit.pack"; }
cp "$repo/bin/mk8-redux-handheld-$version-aarch64.zip" "$out/"
made=("mk8-redux-handheld-$version-aarch64.zip")
[ -z "${APK:-}" ] || { cp "$APK" "$out/mk8-redux-android-$version.apk"; made+=("mk8-redux-android-$version.apk"); }
sums() { (cd "$out" && sha256sum "${made[@]}" > SHA256SUMS.txt); ls -l "$out"; }

if [ "$platform" != linux ]; then
    windows="${WINDOWS_IMAGE:-localhost/mk8-redux-kit-windows}" t=x86_64-pc-windows-gnu
    [ -s "$repo/build/makeshaders.exe" ] || { echo "scripts/build-makeshaders.sh windows comes first"; exit 1; }
    podman image exists "$windows" || podman build -t "$windows" -f "$repo/kit/Containerfile.windows" "$repo/kit"
    kit="$work/kit-windows"
    rm -rf "${kit:?}" && mkdir -p "$kit/bin/pc"
    run "$windows" windows "cd /src && cargo build -q --release --locked --target $t && x86_64-w64-mingw32-strip -o /work/kit-windows/bin/pc/mk8-redux.exe \$CARGO_TARGET_DIR/$t/release/mk8-redux.exe"
    cp "$repo/build/makeshaders.exe" "$kit/bin/pc/"; cp "$repo/build/LICENSES-makeshaders.exe.txt" "$kit/bin/pc/LICENSES.txt"
    cp -r "$repo/bin/MK8 Redux" "$repo/bin/MK8 Redux.sh" "$kit/bin/"
    cp "$repo"/{LICENSE,NOTICE,CREDITS.md,START_HERE.md} "$kit/"
    # what an older kit downloads to update itself
    tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-01-01 -C "$kit" -czf "$out/mk8-redux-kit-$version-x86_64-windows.tar.gz" .
    pack bin LICENSE NOTICE CREDITS.md START_HERE.md
    run "$windows" windows "cd /src/kit && cargo build -q --release --locked --target $t && x86_64-w64-mingw32-strip -o /work/mk8-redux-kit.exe \$CARGO_TARGET_DIR/$t/release/mk8-redux-kit.exe"
    mv "$work/mk8-redux-kit.exe" "$out/MK8_Redux_Kit-$version-x86_64.exe"
    python3 "$repo/kit/licenses.py" "$out/mk8-redux-kit-windows-THIRD_PARTY_LICENSES.txt" $t
    made+=("MK8_Redux_Kit-$version-x86_64.exe" "mk8-redux-kit-$version-x86_64-windows.tar.gz" mk8-redux-kit-windows-THIRD_PARTY_LICENSES.txt)
    [ "$platform" != windows ] || { sums; exit; }
fi

podman image exists "$image" || podman build -t "$image" -f "$repo/kit/Containerfile" "$repo/kit"
# what the window needs, and what scripts/update.sh of an older kit downloads
kit="$work/kit"
rm -rf "${kit:?}" && mkdir -p "$kit/scripts" "$kit/bin"
cp "$repo"/scripts/{build,rebuild,update}.sh "$kit/scripts/"
cp "$repo"/{LICENSE,NOTICE,CREDITS.md,START_HERE.md} "$kit/"
cp -r "$repo/bin/MK8 Redux" "$repo/bin/MK8 Redux.sh" "$repo/bin/pc" "$kit/bin/"
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-01-01 -C "$kit" -czf "$out/mk8-redux-kit-$version-x86_64.tar.gz" .
pack bin scripts LICENSE NOTICE CREDITS.md START_HERE.md
run "$image" target 'cd /src/kit && cargo build -q --release --locked && strip -o /work/mk8-redux-kit $CARGO_TARGET_DIR/release/mk8-redux-kit'
cp "$work/mk8-redux-kit" "$out/"

# an AppImage starts with the program that opens it, appimagetool's own too
from="${APPIMAGE:-$work/appimagetool}"
if [ ! -f "$from" ]; then
    curl -fL -o "$from" https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage
    echo "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0  $from" | sha256sum -c --quiet || { rm -f "$from"; exit 1; }
    chmod +x "$from"
fi
head -c "$("$from" --appimage-offset)" "$from" > "$work/runtime"
app="$work/app"
rm -rf "$app" && mkdir -p "$app/usr/bin"
cp "$work/mk8-redux-kit" "$app/usr/bin/"
ln -s usr/bin/mk8-redux-kit "$app/AppRun"
cat > "$app/mk8-redux-kit.desktop" <<'END'
[Desktop Entry]
Type=Application
Name=MK8 Redux Kit
Comment=Builds MK8 Redux from your own Mario Kart 8
Exec=mk8-redux-kit
Icon=applications-games
Terminal=false
Categories=Game;
END
image_file="$out/MK8_Redux_Kit-$version-x86_64.AppImage"
rm -f "$work/app.squashfs"
mksquashfs "$app" "$work/app.squashfs" -root-owned -noappend -comp zstd -quiet -no-progress
cat "$work/runtime" "$work/app.squashfs" > "$image_file"
chmod 755 "$image_file"
python3 "$repo/kit/licenses.py" "$out/mk8-redux-kit-THIRD_PARTY_LICENSES.txt"
made+=(mk8-redux-kit "mk8-redux-kit-$version-x86_64.tar.gz" "$(basename "$image_file")" mk8-redux-kit-THIRD_PARTY_LICENSES.txt)
sums
