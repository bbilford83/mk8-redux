#!/bin/bash
# scripts/build-makeshaders.sh [pc|windows|android]: tools/makeshaders.c with glslang in it, which makes the game's shaders from its files:
# build/makeshaders for the handhelds, build/makeshaders-pc for this PC or build/makeshaders.exe, all static. Needs what scripts/build-glslang.sh
# needs. DRIVER_IMAGE and GLSLANG as there. The one for the PC also makes what spirv-opt does (Ubuntu package spirv-tools);
# the one for Windows has it built in from its sources by zig (scripts/fetch.sh windows, or SPIRV_TOOLS and ZIG_DIR).
# android has it too and is run where the NDK is, by scripts/android/build.sh: build/makeshaders-android.
# SPIRV_TOOLS=<sources> with pc takes those too: another version makes other shaders.
set -euo pipefail
cd "$(dirname "$0")/.."
. driver/versions
d=$PWD/build/glslang src=$(realpath -m "${GLSLANG:-build/glslang/src}") image=${DRIVER_IMAGE:-localhost/mk8-redux-driver}
stop() { echo "build-makeshaders.sh: $*" >&2; exit 1; }
! command -v git > /dev/null || [ "$(git -C "$src" rev-parse HEAD 2> /dev/null)" = "$GLSLANG_COMMIT" ] || stop "$src isn't glslang at $GLSLANG_COMMIT: scripts/fetch.sh glslang"
make='
F="-O2 $CPU -std=c++17 -fno-exceptions -fno-rtti -DENABLE_SPIRV=1 -DENABLE_OPT=0 -DGLSLANG_OSINCLUDE_$(echo $OS | tr a-z A-Z) -I$SRC -I$D/inc -w"
mkdir -p "$O"; cd "$SRC"
ls glslang/MachineIndependent/*.cpp glslang/MachineIndependent/preprocessor/*.cpp glslang/GenericCodeGen/*.cpp glslang/OSDependent/$OS/*.cpp \
    glslang/ResourceLimits/*.cpp SPIRV/*.cpp | grep -v "c_interface\|CInterface" |
    xargs -P "$JOBS" -I{} sh -ec "o=$O/\$(echo {} | tr / _).o; [ -f \$o ] || nice $CXX $F -c {} -o \$o"
cd "$HERE"; mkdir -p "$O/ours"
for f in runtime/shader tools/makeshaders; do $CC -O2 $CPU -std=gnu11 -w -ffile-prefix-map="$HERE=." -c $f.c -o "$O/ours/$(basename $f).o"; done
$CXX $F $SMALL -c tools/spirv.cpp -o "$O/ours/spirv.o"
$CXX $STATIC -s "$O"/ours/*.o "$O"/*.o $LIBS -o "$OUT.part"; mv "$OUT.part" "$OUT"'
headers() { [ -f "$d/inc/glslang/build_info.h" ] || { mkdir -p "$d/inc/glslang"
    (cd "$src" && python3 build_info.py . -i build_info.h.tmpl -o "$d/inc/glslang/build_info.h" && python3 gen_extension_headers.py -i glslang/ExtensionHeaders -o "$d/inc/glslang/glsl_intrinsic_header.h"); }; }
t=$(realpath -m "${SPIRV_TOOLS:-build/spirv-tools/src}")
spirv_tools() {   # <out folder> <compiler and system>: SPIRV-Tools from its sources
    local o=$1 c=$2
    [ -f "$t/external/spirv-headers/include/spirv/spir-v.xml" ] || stop "$t is missing: scripts/fetch.sh windows"
    mkdir -p "$o/inc"
    (cd "$t"; g=external/spirv-headers/include/spirv/unified1; x=$g/extinst
        lists=(); for l in ,glsl.std.450 ,opencl.std.100 CLDEBUG100_,opencl.debuginfo.100 SHDEBUG100_,nonsemantic.shader.debuginfo ,spv-amd-shader-explicit-vertex-parameter ,spv-amd-shader-trinary-minmax ,spv-amd-gcn-shader \
            ,spv-amd-shader-ballot ,debuginfo ,nonsemantic.clspvreflection ,nonsemantic.vkspreflection TOSA_,tosa.001000.1 ,arm.motion-engine.100 ,nonsemantic.graph.debuginfo ,arm.experimental-ml-operations; do lists+=("--extinst=${l%%,*},$x.${l#*,}.grammar.json"); done
        python3 utils/ggt.py --core-tables-body-output="$o/inc/core_tables_body.inc" --core-tables-header-output="$o/inc/core_tables_header.inc" --spirv-core-grammar=$g/spirv.core.grammar.json "${lists[@]}"
        python3 utils/generate_language_headers.py --extinst-grammar=$x.debuginfo.grammar.json --extinst-output-path="$o/inc/DebugInfo.h"
        python3 utils/generate_language_headers.py --extinst-grammar=$x.opencl.debuginfo.100.grammar.json --extinst-output-path="$o/inc/OpenCLDebugInfo100.h"
        python3 utils/generate_registry_tables.py --xml=external/spirv-headers/include/spirv/spir-v.xml --generator-output="$o/inc/generators.inc"
        echo '"", ""' > "$o/inc/build-version.inc"
        ls source/*.cpp source/util/*.cpp source/val/*.cpp source/opt/*.cpp | grep -v "pch_\|mimalloc" | xargs -P "$JOBS" -I{} sh -ec "o=$o/\$(echo {} | tr / _).o; [ -f \$o ] ||
            nice $c -O2 -std=c++17 -fno-exceptions -fno-rtti -w -I. -Iinclude -I$o/inc -Iexternal/spirv-headers/include -c {} -o \$o")
}
export JOBS=${JOBS:-$(nproc)}
if [ "${1:-}" = windows ]; then
    zig=$(realpath -m "${ZIG_DIR:-build/driver/zig}")/zig o=$PWD/build/spirv-tools/windows
    [ -x "$zig" ] || stop "$zig is missing: scripts/fetch.sh windows"
    export ZIG_GLOBAL_CACHE_DIR=$PWD/build/zig-cache ZIG_LOCAL_CACHE_DIR=$PWD/build/zig-cache
    c="-target x86_64-windows-gnu -fno-sanitize=undefined"
    headers; spirv_tools "$o" "$zig c++ $c -DSPIRV_WINDOWS"
    CPU= CC="$zig cc $c -include $PWD/tools/windows.h" CXX="$zig c++ $c" OS=Windows STATIC=-static SMALL="-DSMALL -I$t/include" LIBS="$o/*.o" SRC=$src D=$d O=$d/windows HERE=$PWD OUT=$PWD/build/makeshaders.exe sh -ec "$make"
    # The licences of what is in it.
    { echo "== glslang 15.1.0 =="; cat "$src/LICENSE.txt"; echo; echo "== SPIRV-Tools =="; cat "$t/LICENSE"
      z=$(dirname "$zig")/lib; for l in libcxx libcxxabi libunwind; do echo; echo "== $l =="; cat "$z/$l/LICENSE.TXT"; done; echo; echo "== mingw-w64 =="; cat "$z/libc/mingw/COPYING"; } > build/LICENSES-makeshaders.exe.txt
    ls -l build/makeshaders.exe
elif [ "${1:-}" = android ]; then
    cc=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang
    headers; o=$PWD/build/spirv-tools/android; spirv_tools "$o" "$cc++ -DSPIRV_ANDROID"
    CPU= CC=$cc CXX=$cc++ OS=Unix STATIC="${STATIC:--static-libstdc++ -Wl,-z,max-page-size=16384}" SMALL="-DSMALL -I$t/include" LIBS="$o/*.o" SRC=$src D=$d O=$d/android HERE=$PWD OUT=${OUT:-$PWD/build/makeshaders-android} sh -ec "$make"
elif [ "${1:-}" = pc ] && [ -n "${SPIRV_TOOLS:-}" ]; then
    headers; o=$PWD/build/spirv-tools/pc; spirv_tools "$o" "g++ -DSPIRV_LINUX"
    CPU= CC=gcc CXX=g++ OS=Unix STATIC=-static SMALL="-DSMALL -I$t/include" LIBS="$o/*.o -lpthread" SRC=$src D=$d O=$d/pc HERE=$PWD OUT=$PWD/build/makeshaders-pc sh -ec "$make"
    ls -l build/makeshaders-pc
elif [ "${1:-}" = pc ]; then
    [ -e /usr/include/spirv-tools/optimizer.hpp ] || stop "/usr/include/spirv-tools/optimizer.hpp is missing (Ubuntu package spirv-tools)"
    headers
    CPU= CC=gcc CXX=g++ OS=Unix STATIC=-static SMALL=-DSMALL LIBS="-lSPIRV-Tools-opt -lSPIRV-Tools -lpthread" SRC=$src D=$d O=$d/pc HERE=$PWD OUT=$PWD/build/makeshaders-pc sh -ec "$make"
    ls -l build/makeshaders-pc
else
    podman image exists "$image" || stop "no container image $image: scripts/fetch.sh glslang"
    [ -f "$d/inc/glslang/build_info.h" ] || stop "scripts/build-glslang.sh comes first"
    podman run --rm --network none --userns=keep-id -v "$PWD:/here" -v "$src:/src:ro" -e JOBS="$JOBS" -e CPU=-mcpu=cortex-a35 -e CC=aarch64-linux-gnu-gcc -e CXX=aarch64-linux-gnu-g++ -e OS=Unix -e STATIC=-static \
        -e SMALL= -e LIBS=-lpthread -e SRC=/src -e D=/here/build/glslang -e O=/here/build/glslang/a64 -e HERE=/here -e OUT=/here/build/makeshaders "$image" sh -ec "$make"
    ls -l build/makeshaders
fi
