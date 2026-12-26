#!/bin/bash
# kit/build-release.sh <out dir>: the kit's window for Linux, carrying the kit
# (bin/ and what starts it), as a program and as an AppImage. Built in the handhelds' image,
# whose old C library runs on most systems: IMAGE names another than
# mk8-redux-kit. APPIMAGE names an AppImage to take the
# opening program from, appimagetool is downloaded without it.
# CARGO_HOME can be a folder with the window's packages in it already.
set -euo pipefail
out="$(realpath -m "${1:?usage: kit/build-release.sh <out dir>}")"
repo="$(cd "$(dirname "$0")/.." && pwd)"
version=$(sed -n 's/^version = "\(.*\)"$/\1/p' "$repo/Cargo.toml" | head -1)
[ "$version" = "$(sed -n 's/^version = "\(.*\)"$/\1/p' "$repo/kit/Cargo.toml" | head -1)" ] || { echo "the kit has another version than $version"; exit 1; }
image="${IMAGE:-localhost/mk8-redux-kit}"
work="$out/.work"
mkdir -p "$work"
podman image exists "$image" || podman build -t "$image" -f "$repo/kit/Containerfile" "$repo/kit"
[ -f "$repo/bin/pc/first-start" ] || { echo "scripts/kit.sh comes first"; exit 1; }
[ "$(cat "$repo/bin/MK8 Redux/engine/VERSION")" = "$version" ] || { echo "bin/ has another version than $version"; exit 1; }
# what the window needs, and what scripts/update.sh of an older kit downloads
kit="$work/kit"
rm -rf "${kit:?}" && mkdir -p "$kit/scripts" "$kit/bin"
cp "$repo"/scripts/{build,rebuild,update}.sh "$kit/scripts/"
cp "$repo"/{LICENSE,NOTICE,CREDITS.md,START_HERE.md} "$kit/"
cp -r "$repo/bin/MK8 Redux" "$repo/bin/MK8 Redux.sh" "$repo/bin/pc" "$kit/bin/"
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-01-01 -C "$kit" -czf "$out/mk8-redux-kit-$version-x86_64.tar.gz" .
cp "$repo/bin/mk8-redux-handheld-$version-aarch64.zip" "$out/"
tar -C "$kit" -cf - bin scripts LICENSE NOTICE CREDITS.md START_HERE.md | python3 -c '
import struct, sys, tarfile, zlib
pack = bytearray()
with tarfile.open(fileobj=sys.stdin.buffer, mode="r|") as kit:
    for item in kit:
        if item.isfile():
            name, data = item.name.encode(), kit.extractfile(item).read()
            pack += struct.pack("<I", len(name)) + name + struct.pack("<IQ", item.mode, len(data)) + data
open(sys.argv[1], "wb").write(zlib.compress(pack, 9))' "$work/kit.pack"
cargo="${CARGO_HOME:-$work/cargo}"; mkdir -p "$cargo"
podman run --rm --userns=keep-id -v "$repo:/src:ro" -v "$work:/work" -v "$cargo:/cargo" -e CARGO_HOME=/cargo -e HOME=/work -e CARGO_TARGET_DIR=/work/target \
    -e MK8_REDUX_KIT_PACK=/work/kit.pack -e RUSTFLAGS="--remap-path-prefix=/cargo=cargo --remap-path-prefix=/src=mk8-redux" "$image" \
    sh -c 'cd /src/kit && cargo build -q --release --locked && strip -o /work/mk8-redux-kit $CARGO_TARGET_DIR/release/mk8-redux-kit'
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
(cd "$out" && sha256sum mk8-redux-kit "mk8-redux-kit-$version-x86_64.tar.gz" "mk8-redux-handheld-$version-aarch64.zip" "$(basename "$image_file")" mk8-redux-kit-THIRD_PARTY_LICENSES.txt > SHA256SUMS.txt)
ls -l "$out"
