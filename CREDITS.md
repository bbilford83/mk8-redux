# Credits

## Pocket Native

The graphics driver, the look of the menu, finding
the screen and the controller, giving the screen back to the handheld's menu,
the entry in the Ports list, the first start's screens, the kit's window and how
the Android app is packaged come from
[Pocket Native](https://github.com/whovian64/pocket-native), my 3DS project.
It's under the MIT license, copyright **fearkov** and **Whovian**, see
`driver/licenses/pocket-native-MIT.txt`. Pocket Native is built on
**fearkov**'s Zakuro and 3dsrecomp.

The interpolation is Pocket Native's too (`between.rs`), rewritten for Vulkan.

Writing the game's ARM64 code without a compiler (`src/native.rs`,
`runtime/written.c`) follows the outline of Pocket Native's own, which
**itsaldrincr** began (MIT).

## Graphics driver

The Vulkan driver is PanVK from [Mesa](https://www.mesa3d.org), mostly under the
MIT license, by Mesa's contributors. It's built from
[mali-panvk](https://github.com/JimVulkan/mali-panvk) by **JimVulkan**, a
version of Mesa 27.0.0-devel, with the changes in `driver/patches`. A build puts
the licenses next to the driver, in `vk/LICENSES.txt`.

The list of GPU counters in `tools/g52_counters.h` is made from Mesa's
description of the Mali-G52 (Arm, MIT).

## Shader compiler

[glslang](https://github.com/KhronosGroup/glslang) by the Khronos Group and its
contributors makes shaders on the handheld. It has several licenses, mostly
BSD-style. They are next to the program in a build, in
`LICENSES-glslangValidator.txt`, with those of the libraries inside it.

`makeshaders` has the same library and the same GNU C Library in it, so that
file goes for it too. `scripts/build-makeshaders.sh` builds it again with
another version of either. The one for the PC also has
[SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) (Apache-2.0,
`Apache-2.0.txt`), and so do the ones for Windows and Android, with LLVM's
libc++ (Apache-2.0 with LLVM exceptions). The one for Windows also has parts of
[mingw-w64](https://www.mingw-w64.org). Their licenses come with them.

## Libraries

- [SDL2](https://www.libsdl.org) (zlib license) opens the window in the PC
  build. It isn't included, the PC or handheld brings its own.
- Rust packages in the tool that reads the game:
  [ruzstd](https://crates.io/crates/ruzstd) and
  [twox-hash](https://crates.io/crates/twox-hash) (MIT),
  [miniz_oxide](https://crates.io/crates/miniz_oxide) (MIT, Zlib or Apache-2.0)
  and [adler2](https://crates.io/crates/adler2) (0BSD, MIT or Apache-2.0).

The memory saver and the save states use
[LZ4](https://github.com/lz4/lz4)'s block format, with code of their own.

The kit's window uses [egui](https://github.com/emilk/egui) and the packages it
needs. Their licenses come with each release, in
`mk8-redux-kit-THIRD_PARTY_LICENSES.txt`.

## Fonts

Both are under the SIL Open Font License 1.1, the texts are in `assets/fonts`:

- **Noto Sans Bold**, Copyright 2010-2020 Google LLC, stands in for the
  console's own font.
- **M PLUS Rounded 1c**, Copyright 2016 The Rounded M+ Project Authors, is the
  menu's font.

## Tools used to build it

These aren't part of the program: Rust, GCC, Clang and LLVM, Podman with Ubuntu
images, [Meson](https://mesonbuild.com), [Zig](https://ziglang.org) as a cross
compiler, SPIRV-Tools and GStreamer. The tests compare translated instructions
with [QEMU](https://www.qemu.org).

## Mario Kart 8

The game belongs to Nintendo. Nothing of it is included here, and this project
is not affiliated with or endorsed by Nintendo.
