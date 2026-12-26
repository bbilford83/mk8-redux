#!/bin/bash
# scripts/build-glslang.sh: glslangValidator for the handheld, static, to build/glslang. After scripts/fetch.sh glslang,
# or with GLSLANG=<a clone of your own>. DRIVER_IMAGE=name: another container image. Downloads nothing.
set -euo pipefail
cd "$(dirname "$0")/.."
. driver/versions
d=$PWD/build/glslang src=$(realpath -m "${GLSLANG:-build/glslang/src}") image=${DRIVER_IMAGE:-localhost/mk8-redux-driver}
stop() { echo "build-glslang.sh: $*" >&2; exit 1; }
[ "$(git -C "$src" rev-parse HEAD 2> /dev/null)" = "$GLSLANG_COMMIT" ] || stop "$src isn't glslang at $GLSLANG_COMMIT: scripts/fetch.sh glslang"
podman image exists "$image" || stop "no container image $image: scripts/fetch.sh glslang"
mkdir -p "$d/inc/glslang" "$d/o"
podman run --rm --network none --userns=keep-id -v "$d:/w" -v "$src:/src:ro" -e JOBS="${JOBS:-$(nproc)}" "$image" sh -ec '
cd /src
python3 build_info.py . -i build_info.h.tmpl -o /w/inc/glslang/build_info.h
python3 gen_extension_headers.py -i glslang/ExtensionHeaders -o /w/inc/glslang/glsl_intrinsic_header.h
F="-O2 -mcpu=cortex-a35 -std=c++17 -fno-exceptions -fno-rtti -DENABLE_SPIRV=1 -DENABLE_OPT=0 -DGLSLANG_OSINCLUDE_UNIX -I/src -I/w/inc -w"
ls glslang/MachineIndependent/*.cpp glslang/MachineIndependent/preprocessor/*.cpp glslang/GenericCodeGen/*.cpp glslang/OSDependent/Unix/*.cpp \
    glslang/ResourceLimits/*.cpp SPIRV/*.cpp StandAlone/StandAlone.cpp | grep -v "c_interface\|CInterface" |
    xargs -P "$JOBS" -I{} sh -ec "o=/w/o/\$(echo {} | tr / _).o; [ -f \$o ] || nice aarch64-linux-gnu-g++ $F -c {} -o \$o"
aarch64-linux-gnu-g++ -static -s -O2 $(ls /w/o/*.o | sort) -o /w/glslangValidator
# The licences of what is in it: it is linked statically, so the C and C++ libraries as well.
d=/usr/share/doc c=/usr/share/common-licenses
{ echo "== glslang 15.1.0 =="; echo; cat LICENSE.txt
  echo; echo "== The GNU C Library (glibc), linked in statically, LGPL 2.1 or later =="
  echo "The LGPL asks whoever passes this program on to make relinking it with another glibc possible:"
  echo "scripts/build-glslang.sh and the glslang source it names do that."; echo; cat $d/libc6-dev-arm64-cross/copyright; echo; cat $c/LGPL-2.1
  echo; echo "== libstdc++ and libgcc, linked in statically, GPL 3 with the GCC Runtime Library Exception =="; echo; cat $d/gcc-13-cross-base/copyright; echo; cat $c/GPL-3
} > /w/LICENSES-glslangValidator.txt'
ls -l "$d/glslangValidator"
