#!/bin/bash
# scripts/build-makeshaders.sh [pc]: tools/makeshaders.c with glslang in it, which makes the game's shaders from its files:
# build/makeshaders for the handhelds or build/makeshaders-pc for this PC, both static. Needs what scripts/build-glslang.sh
# needs. DRIVER_IMAGE and GLSLANG as there. The one for the PC also makes what spirv-opt does (Ubuntu package spirv-tools).
set -euo pipefail
cd "$(dirname "$0")/.."
. driver/versions
d=$PWD/build/glslang src=$(realpath -m "${GLSLANG:-build/glslang/src}") image=${DRIVER_IMAGE:-localhost/mk8-redux-driver}
stop() { echo "build-makeshaders.sh: $*" >&2; exit 1; }
[ "$(git -C "$src" rev-parse HEAD 2> /dev/null)" = "$GLSLANG_COMMIT" ] || stop "$src isn't glslang at $GLSLANG_COMMIT: scripts/fetch.sh glslang"
make='
F="-O2 $CPU -std=c++17 -fno-exceptions -fno-rtti -DENABLE_SPIRV=1 -DENABLE_OPT=0 -DGLSLANG_OSINCLUDE_UNIX -I$SRC -I$D/inc -w"
mkdir -p "$O"; cd "$SRC"
ls glslang/MachineIndependent/*.cpp glslang/MachineIndependent/preprocessor/*.cpp glslang/GenericCodeGen/*.cpp glslang/OSDependent/Unix/*.cpp \
    glslang/ResourceLimits/*.cpp SPIRV/*.cpp | grep -v "c_interface\|CInterface" |
    xargs -P "$JOBS" -I{} sh -ec "o=$O/\$(echo {} | tr / _).o; [ -f \$o ] || nice ${CROSS}g++ $F -c {} -o \$o"
cd "$HERE"; mkdir -p "$O/ours"
for f in runtime/shader tools/makeshaders; do ${CROSS}gcc -O2 $CPU -std=gnu11 -w -ffile-prefix-map="$HERE=." -c $f.c -o "$O/ours/$(basename $f).o"; done
${CROSS}g++ $F $SMALL -c tools/spirv.cpp -o "$O/ours/spirv.o"
${CROSS}g++ $STATIC -s "$O"/ours/*.o "$O"/*.o $LIBS -lpthread -o "$OUT.part"; mv "$OUT.part" "$OUT"'
if [ "${1:-}" = pc ]; then
    [ -e /usr/include/spirv-tools/optimizer.hpp ] || stop "/usr/include/spirv-tools/optimizer.hpp is missing (Ubuntu package spirv-tools)"
    [ -f "$d/inc/glslang/build_info.h" ] || { mkdir -p "$d/inc/glslang"
        (cd "$src" && python3 build_info.py . -i build_info.h.tmpl -o "$d/inc/glslang/build_info.h" && python3 gen_extension_headers.py -i glslang/ExtensionHeaders -o "$d/inc/glslang/glsl_intrinsic_header.h"); }
    JOBS=${JOBS:-$(nproc)} CPU= CROSS= STATIC=-static SMALL=-DSMALL LIBS="-lSPIRV-Tools-opt -lSPIRV-Tools" SRC=$src D=$d O=$d/pc HERE=$PWD OUT=$PWD/build/makeshaders-pc sh -ec "$make"
    ls -l build/makeshaders-pc
else
    podman image exists "$image" || stop "no container image $image: scripts/fetch.sh glslang"
    [ -f "$d/inc/glslang/build_info.h" ] || stop "scripts/build-glslang.sh comes first"
    podman run --rm --network none --userns=keep-id -v "$PWD:/here" -v "$src:/src:ro" -e JOBS="${JOBS:-$(nproc)}" -e CPU=-mcpu=cortex-a35 -e CROSS=aarch64-linux-gnu- -e STATIC=-static \
        -e SMALL= -e LIBS= -e SRC=/src -e D=/here/build/glslang -e O=/here/build/glslang/a64 -e HERE=/here -e OUT=/here/build/makeshaders "$image" sh -ec "$make"
    ls -l build/makeshaders
fi
