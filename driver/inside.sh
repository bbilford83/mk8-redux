# driver/inside.sh: what scripts/build-driver.sh runs in the container. After Pocket Native's kit/build-panvk.sh.
set -euo pipefail
export MESA_GIT_SHA1_OVERRIDE=58f2c55854
cd /w/src/mali-panvk
meson=(python3 /meson/meson.py)
mkdir -p /w/wrap /w/pkgempty /w/zigcache /w/out
# Mesa's own tools for this PC, which compile the driver's built-in shaders
if [ ! -x /w/hosttools/panfrost_compile ]; then
cd /w/src-host/mali-panvk
[ -f /w/build-host/build.ninja ] || PATH=/usr/lib/llvm-18/bin:$PATH "${meson[@]}" setup /w/build-host . -Dbuildtype=debugoptimized -Dmesa-clc=enabled -Dprecomp-compiler=enabled \
  -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dplatforms= -Dllvm=enabled -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled -Dgbm=disabled \
  -Dtools= -Dvideo-codecs= -Dallow-fallback-for=libdrm --force-fallback-for=libdrm,expat,zlib -Dlibdrm:default_library=static
PATH=/usr/lib/llvm-18/bin:$PATH ninja -j"$JOBS" -C /w/build-host src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 src/panfrost/clc/panfrost_compile
cp /w/build-host/src/compiler/clc/mesa_clc /w/build-host/src/compiler/spirv/vtn_bindgen2 /w/build-host/src/panfrost/clc/panfrost_compile /w/hosttools/
cd /w/src/mali-panvk
fi
printf '#!/bin/sh\nexec /zig/zig cc -target aarch64-linux-gnu.2.27 -mcpu=cortex_a35 "$@"\n' > /w/wrap/cc
note=$(echo "$PANVK_ID" | sed 's/../0x&,/g; s/,$//')
cat > /w/wrap/c++ <<WRAP
#!/bin/bash
# zig wants the version script in one word and makes no build id, which the
# driver reads of itself: a note of our own takes its place
args=() id=(); for a; do case "\$a" in -Wl,--version-script) v=1;; -Wl,--version-script,*) args+=("-Wl,--version-script=\${a#-Wl,--version-script,}");; -Wl,--build-id*) ;; -Wl,*) if [ -n "\$v" ]; then args+=("-Wl,--version-script=\${a#-Wl,}"); v=; else args+=("\$a"); fi;; -shared) args+=("\$a"); id=(/w/wrap/id.S);; *) if [ -n "\$v" ]; then args+=("-Wl,--version-script=\$a"); v=; else args+=("\$a"); fi;; esac; done
exec /zig/zig c++ -target aarch64-linux-gnu.2.27 -mcpu=cortex_a35 "\${args[@]}" "\${id[@]}"
WRAP
printf '.section .note.gnu.pn,"aR",@note\n.balign 4\n.long 4, 20, 3\n.asciz "GNU"\n.byte %s\n' "$note" > /w/wrap/id.S
for t in ar ranlib; do printf '#!/bin/sh\nexec /zig/zig %s "$@"\n' $t > /w/wrap/$t; done
chmod +x /w/wrap/*
cat > /w/cross.ini <<INI
[binaries]
c = '/w/wrap/cc'
cpp = '/w/wrap/c++'
ar = '/w/wrap/ar'
ranlib = '/w/wrap/ranlib'
strip = 'aarch64-linux-gnu-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = ['/w/pkgempty']
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'cortex-a35'
endian = 'little'
INI
export PATH=/w/hosttools:$PATH ZIG_GLOBAL_CACHE_DIR=/w/zigcache ZIG_LOCAL_CACHE_DIR=/w/zigcache
[ -f /w/build/build.ninja ] || "${meson[@]}" setup /w/build . --cross-file /w/cross.ini \
  -Dbuildtype=release -Db_ndebug=true -Dplatforms= -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dvulkan-layers= -Dtools= -Dvideo-codecs= \
  -Dmesa-clc=system -Dprecomp-compiler=system -Dllvm=disabled -Dzstd=disabled -Dlmsensors=disabled -Dperfetto=false -Dlibunwind=disabled -Dvalgrind=disabled \
  -Dglx=disabled -Dgbm=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled \
  -Dallow-fallback-for=libdrm,perfetto --force-fallback-for=expat,libdrm,zlib -Dlibdrm:default_library=static -Dexpat:default_library=static -Dzlib:default_library=static
ninja -j"$JOBS" -C /w/build src/panfrost/vulkan/libvulkan_panfrost.so
aarch64-linux-gnu-strip -o /w/out/libvulkan_panfrost.so /w/build/src/panfrost/vulkan/libvulkan_panfrost.so
{
    echo "== PanVK, Mesa 27.0.0-devel by way of mali-panvk (MIT) =="
    echo "https://github.com/JimVulkan/mali-panvk"
    echo
    echo "The Vulkan driver for Mali Bifrost GPUs, libvulkan_panfrost.so, built from Mesa"
    echo "with the changes in driver/patches. Copyright the Mesa contributors."
    echo
    cat docs/license.rst
    echo
    echo "== Expat 2.5.0 (MIT), built into PanVK =="
    echo
    cat subprojects/expat-2.5.0/COPYING
    echo
    echo "== zlib 1.3.1 (Zlib), built into PanVK =="
    echo
    cat subprojects/zlib-1.3.1/LICENSE
    echo
    echo "== libdrm 2.4.133 (MIT), built into PanVK =="
    echo
    awk '/Copyright 1999 Precision/{p=1} p{sub(/^ \* ?/, ""); print} /DEALINGS IN THE SOFTWARE/{if(p){exit}}' subprojects/libdrm-2.4.133/xf86drm.c
    echo
    echo "== What else is built into PanVK: SoftFloat, BLAKE3, xxHash, radix sort, C11 threads (from mali-panvk's android/NOTICE.txt) =="
    echo
    cat android/NOTICE.txt
    for part in libcxx libcxxabi libunwind; do
        echo
        echo "== LLVM $part, from zig, linked in =="
        echo
        cat /zig/lib/$part/LICENSE.TXT
    done
    echo
    echo "== zig (MIT), whose compiler_rt is linked in =="
    echo
    cat /zig/LICENSE
} > /w/out/LICENSES.txt
