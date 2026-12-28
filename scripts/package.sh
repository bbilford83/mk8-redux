#!/bin/bash
# scripts/package.sh <out dir>: "MK8 Redux" and "MK8 Redux.sh", the same for every handheld and without anything of the
# game, and a .zip of both, from parts that are built already. Each can be taken from another place:
#   ENGINE=build/engine            mk8 and mk8-redux, scripts/compile.sh <game> engine
#   MAKESHADERS=build/makeshaders  scripts/build-makeshaders.sh
#   SHADERS=assets                 shaders.list and shaders.recipes
#   DRIVER=build/driver/out        scripts/build-driver.sh
#   GLSLANG=build/glslang          scripts/build-glslang.sh
#   FIRST=build/first-start        scripts/build-first-start.sh
set -euo pipefail
out="$(realpath -m "${1:?usage: scripts/package.sh <out dir>}")"
cd "$(dirname "$0")/.."
engine=${ENGINE:-build/engine} makeshaders=${MAKESHADERS:-build/makeshaders} shaders=${SHADERS:-assets}
driver=${DRIVER:-build/driver/out} glslang=${GLSLANG:-build/glslang} first=${FIRST:-build/first-start}
version=$(sed -n 's/^version = "\(.*\)"$/\1/p' Cargo.toml | head -1)
missing=0
for f in "$engine/mk8" "$engine/mk8-redux" "$makeshaders" "$shaders/shaders.list" "$shaders/shaders.recipes" "$driver/libvulkan_panfrost.so" \
    "$driver/LICENSES.txt" "$glslang/glslangValidator" "$glslang/LICENSES-glslangValidator.txt" "$first"; do
    [ -s "$f" ] || { echo "package.sh: $f is missing" >&2; missing=1; }
done
[ $missing = 0 ] || exit 1
for f in "$engine/mk8" "$engine/mk8-redux" "$makeshaders" "$driver/libvulkan_panfrost.so" "$glslang/glslangValidator" "$first"; do
    # ELF, 64-bit, ARM
    [ "$(od -An -tx1 -N20 "$f" | tr -d ' \n' | cut -c1-10,37-40)" = 7f454c4602b700 ] || { echo "package.sh: $f isn't a program for the handhelds" >&2; exit 1; }
done
to="$out/MK8 Redux"
[ ! -e "$to" ] || { echo "package.sh: $to is there already" >&2; exit 1; }
e="$to/engine"       # the player's own things are beside it, so an update can replace all of it
mkdir -p "$e/vk" "$e/licenses" "$to/roms"
cp "$engine/mk8" "$engine/mk8-redux" "$makeshaders" "$glslang/glslangValidator" "$first" "$e/"
cp "$driver/libvulkan_panfrost.so" "$e/vk/"
cp scripts/update-handheld.sh "$e/update.sh"
cp scripts/play.sh scripts/screen.sh scripts/fast.sh LICENSE NOTICE CREDITS.md "$e/"
cp "$shaders/shaders.list" "$e/spirv.list"; cp "$shaders/shaders.recipes" "$e/spirv.recipes"
cp assets/fonts/menu.font assets/fonts/font.ttf "$e/"
cp LICENSES/* assets/fonts/OFL-font.ttf.txt assets/fonts/OFL-menu.font.txt "$glslang/LICENSES-glslangValidator.txt" "$e/licenses/"
cp "$driver/LICENSES.txt" "$e/licenses/driver.txt"
echo "$version" > "$e/VERSION"
cp scripts/launcher.sh "$out/MK8 Redux.sh"
cat > "$to/roms/PUT YOUR GAME HERE.txt" <<'END'
Copy your own Mario Kart 8 for the Wii U into this folder, as a .wua file or as
a dumped folder with code and content in it. It has to be the US version without
updates. Then open MK8 Redux under Ports on the handheld.
END
find "$to" -type f -exec chmod 644 {} +
chmod 755 "$e"/{mk8,mk8-redux,makeshaders,glslangValidator,first-start,play.sh,screen.sh,fast.sh,update.sh} "$out/MK8 Redux.sh"
# first-start looks for damaged files with it, and goes by it which of the game's files it has to make anew
(cd "$e" && find . -type f ! -name engine.sha256 | sed 's/^\.\///' | LC_ALL=C sort | tr '\n' '\0' | xargs -0 sha256sum > "$out/sums" && mv "$out/sums" engine.sha256)
zip="$out/mk8-redux-handheld-$version-aarch64.zip"
python3 - "$out" "$zip" <<'END'
import os, sys, zipfile
out, name = sys.argv[1:]
files = ["MK8 Redux.sh"] + sorted(os.path.relpath(os.path.join(d, f), out) for d, _, fs in os.walk(os.path.join(out, "MK8 Redux")) for f in fs)
with zipfile.ZipFile(name, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in files:
        i = zipfile.ZipInfo(f, (2026, 1, 1, 0, 0, 0)); i.compress_type = zipfile.ZIP_DEFLATED
        i.external_attr = (0o100000 | os.stat(os.path.join(out, f)).st_mode & 0o777) << 16
        z.writestr(i, open(os.path.join(out, f), "rb").read())
END
du -sh "$to" "$zip"
