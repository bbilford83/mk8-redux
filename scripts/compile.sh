#!/bin/bash
# scripts/compile.sh <game> pc       builds build/x64/mk8 for this PC
# scripts/compile.sh <game> rgds     builds the folder build/rgds for the Anbernic RG DS
# scripts/compile.sh <game> r36s     the same for the R36S and similar ones
# scripts/compile.sh <game> engine   the folder build/engine: a program for all of them without any of the game's code,
#                                    and the tool that writes that code on the handheld itself, from its owner's game
# One step of scripts/build.sh, which does all of them.
# <game> is your own dump: a folder with code/Turbo.rpx and content/ in it, or a .wua file.
#
# Nothing is downloaded. What is missing is said, with what brings it (scripts/fetch.sh).
# JOBS=n: compile jobs at once (as many as there are cores).
# IMAGE=name: another container image than mk8-redux-build.
# TRAIN=0: leave out the training races (a handheld build is then slower to play, quicker to make).
# CHECK=1: only say what is missing on this PC.
set -euo pipefail
export LC_ALL=C   # files in one order everywhere
cd "$(dirname "$0")/.."
stop() { echo "compile.sh: $*" >&2; exit 1; }
[ $# -eq 2 ] || { sed -n '2,15s/^# \{0,1\}//p' "$0"; exit 2; }
game=$1 target=$2 jobs=${JOBS:-$(nproc)} image=${IMAGE:-localhost/mk8-redux-build}
case $target in
pc) ;;
rgds) tune=cortex-a55 ;;
r36s) tune=cortex-a35 ;;
engine) tune=cortex-a55 ;;
*) stop "unknown target $target: pc, rgds, r36s or engine" ;;
esac

# --- what must be there ---
missing=()
need() { command -v "$1" > /dev/null || missing+=("$1 (Ubuntu package $2)"); }
header() { [ -e "/usr/include/$1" ] || missing+=("/usr/include/$1 (Ubuntu package $2)"); }
need cargo "cargo, or rustup.rs"; need make make; need gcc gcc; need python3 python3
header SDL2/SDL.h libsdl2-dev; header EGL/egl.h libegl-dev; header GLES3/gl32.h libgles-dev; header vulkan/vulkan.h libvulkan-dev
if [ "$target" != pc ]; then
    need clang-18 clang-18; need ld.lld-18 lld-18; need llvm-profdata-18 llvm-18; need podman podman
    [ -z "${CHECK:-}" ] && command -v podman > /dev/null && { podman image exists "$image" || missing+=("the container image $image (scripts/fetch.sh container)"); }
fi
[ ${#missing[@]} = 0 ] || { printf 'missing: %s\n' "${missing[@]}" >&2; exit 1; }
[ -z "${CHECK:-}" ] || exit 0

# --- the game ---
[ -e "$game" ] || stop "$game isn't there"
cargo build -q --release --locked --offline 2> /dev/null || cargo build -q --release --locked --offline || stop "the translator didn't build. If Rust packages are missing: scripts/fetch.sh crates"
tool=target/release/mk8-redux
if [ ! -d "$game" ]; then
    case $game in *.wua) ;; *) stop "$game is neither a folder nor a .wua" ;; esac
    from="$(realpath "$game") $(stat -c '%s %Y' "$game")"
    [ "$(cat dump/.from 2> /dev/null)" = "$from" ] || {
        echo "unpacking $game to dump/ (some 4 GB)"; rm -rf dump.part; "$tool" unpack "$game" dump.part
        echo "$from" > dump.part/.from; rm -rf dump; mv dump.part dump; }
    game=dump
fi
mapfile -t found < <(find -L "$game" -maxdepth 4 -path '*/code/Turbo.rpx')
[ ${#found[@]} -gt 0 ] || stop "no code/Turbo.rpx in $game: is it an unpacked dump of Mario Kart 8 (Wii U)?"
[ ${#found[@]} = 1 ] || stop "more than one game in $game, name one of their folders: ${found[*]}"
game=$(dirname "$(dirname "${found[0]}")")
for f in content/data/objflow.byaml content/course content/audio content/ui; do [ -e "$game/$f" ] || stop "$game/$f is missing: the dump isn't whole"; done
empty=$(find -L "$game/content" -type f -size 0 | wc -l)
[ "$empty" -lt 50 ] || stop "$empty files in $game/content are empty: the dump isn't whole"
# The hand-written functions are at this version's addresses.
known=a72478f21501b21e118a03b92059bb6add7e6f01fa6824fbc961738a4dc74ab9
[ "$(sha256sum < "$game/code/Turbo.rpx" | cut -c1-64)" = $known ] ||
    [ -n "${OTHER_VERSION:-}" ] || stop "$game/code/Turbo.rpx isn't the version this was made for (region, or an update put in?). OTHER_VERSION=1 tries it all the same."

mkdir -p build
translate() { "$tool" translate "$game/code/Turbo.rpx" build/gen > build/translate.log || { cat build/translate.log; stop "translating failed"; }; }
build() { nice make -s -j"$jobs" "$@"; }
echo "translating the game"
translate
cp -f assets/fonts/font.ttf assets/fonts/menu.font build/gen/
ln -sfn "$(realpath "$game/content")" build/content
if [ "$target" = pc ]; then
    echo "compiling for this PC"
    build ARCH=x64 PGO=0
    echo "built build/x64/mk8; scripts/run-pc.sh starts it"
    exit
fi

# --- training: which functions indirect calls reach, and what runs the most ---
if [ "${TRAIN:-1}" = 1 ]; then
    if [ ! -s build/calls.txt ]; then
        echo "compiling and playing three races to see where calls go"
        build calls
        [ -s build/calls.txt ] || stop "the calls race left nothing"
        translate
    fi
    if [ ! -s build/train.profdata ]; then
        command -v glslangValidator > /dev/null || stop "the training races need glslangValidator (Ubuntu package glslang-tools); TRAIN=0 leaves them out"
        echo "compiling and playing four Grands Prix for the compiler's profile, some 9 minutes"
        build train
        [ -s build/train.profdata ] || stop "the training races left nothing. They need Vulkan; TRAIN=0 leaves them out"
    fi
fi
[ -s build/train.profdata ] && pgo=1 || pgo=0

# --- the handheld's program ---
in_container() { podman run --rm --network none --userns=keep-id -v "$PWD:/src" -w /src "$image" "$@"; }
if [ ! -d build/sysroot ]; then
    rm -rf build/sysroot.part; mkdir -p build/sysroot.part/gcc
    in_container sh -ec 'cd build/sysroot.part; cp -r /usr/aarch64-linux-gnu/include /usr/aarch64-linux-gnu/lib .
        g=$(dirname "$(aarch64-linux-gnu-gcc -print-libgcc-file-name)"); cp -r "$g/include" gcc/; mkdir gcclib; cp "$g"/*.o "$g"/*.a gcclib/'
    mv build/sysroot.part build/sysroot
fi
# This PC's graphics headers. SDL's are split by processor, but nothing used here differs.
rm -rf build/include; mkdir -p build/include
for h in EGL GLES2 GLES3 KHR SDL2 vulkan vk_video; do [ ! -d /usr/include/$h ] || cp -rpL /usr/include/$h build/include/; done
real=$(ls /usr/include/*/SDL2/_real_SDL_config.h 2> /dev/null | head -1)
[ -z "$real" ] || grep -v HAVE_IMMINTRIN_H "$real" > build/include/SDL2/SDL_config.h

code=()
if [ "$target" = engine ]; then
    code=(GAME=written)
    # The setup tool needs nothing of the system it runs on.
    command -v aarch64-linux-gnu-gcc > /dev/null || stop "aarch64-linux-gnu-gcc is missing (Ubuntu package gcc-aarch64-linux-gnu)"
    for a in aarch64 x86_64; do
        RUSTFLAGS="-A linker-messages -C target-feature=+crt-static --remap-path-prefix=$PWD=. --remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=cargo" CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER=aarch64-linux-gnu-gcc \
            cargo build -q --release --locked --offline --target $a-unknown-linux-gnu || stop "the setup tool didn't build for $a (rustup target add $a-unknown-linux-gnu)"
    done
fi
echo "compiling for $target (profile: $pgo)"
o=build/$target.o
mkdir -p "$o"
flags="-ffunction-sections -fsplit-machine-functions"
# Other flags or another profile: all of it again.
now="merged $flags $tune $pgo $([ $pgo = 0 ] || sha256sum < build/train.profdata)"
[ "$(cat "$o/flags" 2> /dev/null)" = "$now" ] || rm -f "$o"/*.o
echo "$now" > "$o/flags"
build ARCH=a64 TUNE=$tune PGO=$pgo O="$o" GAME_CC=clang-18 DEFS="$flags" "${code[@]}" game
in_container nice make -s -j"$jobs" ARCH=a64 PGO=$pgo O="$o" "${code[@]}" rest
L=build/sysroot/lib C=build/sysroot/gcclib
rm -f "$o/mk8.lld"
objects=("$o/game.o")   # and ours that aren't in it
for f in runtime/*.c; do n=$(basename "$f" .c); case " $(sed -n 's/^MERGED = //p' Makefile) " in *" $n "*) ;; *) objects+=("$o/$n.o") ;; esac; done
ld.lld-18 --image-base=0x400000 -z separate-code -z max-page-size=0x200000 -z keep-text-section-prefix \
    -dynamic-linker /lib/ld-linux-aarch64.so.1 --hash-style=gnu --eh-frame-hdr --build-id -o "$o/mk8.lld" \
    $L/crt1.o $L/crti.o $C/crtbegin.o "${objects[@]}" \
    "$o/libSDL2-2.0.so.0" "$o/libEGL.so.1" "$o/libGLESv2.so.2" $L/libm.so.6 $L/libpthread.so.0 $L/libpthread_nonshared.a \
    $L/libdl.so.2 $L/libc.so.6 $L/libc_nonshared.a $L/ld-linux-aarch64.so.1 $C/libgcc.a $L/libgcc_s.so.1 $C/crtend.o $L/crtn.o
if [ "$target" = engine ]; then python3 tools/nocode.py build/gen/image.bin "$o/mk8.lld" target/{aarch64,x86_64}-unknown-linux-gnu/release/mk8-redux; fi
out=build/$target
mkdir -p "$out"
cp "$o/mk8.lld" "$out/mk8.part"; chmod 755 "$out/mk8.part"; mv "$out/mk8.part" "$out/mk8"
if [ "$target" = engine ]; then
    cp target/aarch64-unknown-linux-gnu/release/mk8-redux "$out/mk8-redux"; cp target/x86_64-unknown-linux-gnu/release/mk8-redux "$out/mk8-redux-pc"
    echo "built $out; scripts/kit.sh puts it together with the rest"
else echo "built $out/mk8, with the game's code in it: only for tests"; fi
