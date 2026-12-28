# Taking in a new version

The speed work happens in scratch trees; this tree is the clean one that others build from. It takes in a version only
when the person who made it says it passed its race tests. Nothing here is improved on the side: a change that isn't in
such a version doesn't go in, apart from the build itself (`scripts/`, `Makefile`, `tools/`, `driver/` without the patches).

## What a version consists of

| Part | Where it goes | Notes |
|---|---|---|
| `runtime/` | `runtime/`, all of it | hot code: copy it, don't tidy it |
| `src/` | `src/` | keep `text` in `main.rs`, which `scripts/test.sh` needs, and the removal of old `codeNNN.c` in `generate.rs` |
| `tests/`, `tools/` | the same | `tools/shaders.py` is only here |
| `Makefile` | by hand, change by change | this one has `-ffile-prefix-map`, three calls races, `PGO=0` with clang, `code.h` as something to wait for |
| driver patches | `driver/patches/NN-name.patch` | the next free number; they are applied in order |
| settings in the installed `play.sh` | `scripts/play.sh` | every variable, also those that look like tests. The R36S's go to the small handhelds' line, what both have to the common ones |

Ask for whatever is missing. In particular: the settings that belong to a change (most are off without their variable),
and whether a driver patch changes the shaders the driver makes.

Never take: `dump/`, `reference/`, `build/`, captures (`*.cap`), profiles (`*.profraw`, `*.profdata`), `calls.txt`,
generated C, SPIR-V, shader text, states, pictures of the game. They are made from the game. `.gitignore` leaves most out,
but look at `git status` all the same.

## In this order

1. **Compare first.** `diff -ru` between the version and this tree, file by file. Every difference is either part of the new version
   or one of the build changes in the table above. Anything else: ask.
2. **Copy** the files. For a driver patch, make it from a clean tree with all patches before it applied, by `git diff`, so
   that it has no folder names or dates of anybody's computer in it.
3. **Compare a driver patch with the source the tested driver was built from**, not only with the patch file. Patch 08 once lacked a line
   that the tested driver had.
4. **`driver/cache-id`**: a new number (40 hex digits) if the driver now makes other shaders from the same input. The
   same number if not, or everybody's shader cache is thrown away for nothing. When unsure, a new one.
   Mesa's tools for the PC are built from patch 01 alone, as they were for the tested driver (`scripts/build-driver.sh`). Built with all patches
   they give another driver file: its own small shaders come out differently.
5. **No personal data**: `grep -rnE '/home/|/mnt/|/media/|@' --exclude-dir=build --exclude-dir=target .` shows no path or
   address of a person's computer.
6. **Build for the PC**: `scripts/compile.sh <dump> pc`. A message `runtime/native.c: no function at ...` means that `src/` and `runtime/` don't belong together.
7. **Test**: `scripts/test.sh <dump>`; all of it passes. For a change in `runtime/` or `src/`: 30 starts (`scripts/test.sh <dump> 30`)
   and 5 with the picture drawn (`LOOK=1 scripts/test.sh <dump> 5`). Exit 0 alone proves nothing: a frozen game ends with 0 too, which
   is why the script looks for `0.0 fps`.
8. **Build for the handheld**: `scripts/compile.sh <dump> engine`, and `scripts/build-driver.sh` if the driver changed.
9. **Compare with the tested program.** Put the version's own `calls.txt` and `train.profdata` in an empty copy's `build/`, build there, and
   compare the code: `llvm-objcopy-18 --dump-section .text=a <program>` for both (`.text`, `.text.hot`, `.text.unlikely`, `.text.split`, `.rodata`, `.data`).
   They are alike to the byte if the sources are. The driver: `sha256sum` of the whole file.
   Don't put those two files anywhere else, they are made from the game.
10. **Load check and rebuild**: `scripts/check-loads.sh` binds every symbol against glibc 2.27. Then run `scripts/compile.sh` once more over the
    `build/` of the version before: it has to work without deleting anything, and give the same program as a clean copy with the same two files.
11. **On a handheld**: a whole cup, then 30 starts, before anybody is told to install it. The release tree itself can't show this.
12. **Say what changed** in the notes for users: new settings, whether old save states still load (never after a new program:
    a state fits only the build that made it; saves do), whether shaders have to be made anew.

## The program without the game's code

`scripts/compile.sh <dump> engine` makes `build/engine`: `mk8` for every handheld, without any of the game's code, and
`mk8-redux`, which needs no libraries and makes the rest on the handheld (`mk8-redux-pc` is the same for a PC):

    mk8-redux setup <game.wua or dumped folder> <folder>   # content/, written.bin and image.bin; stopped, it goes on
    ./mk8 <folder>/image.bin <folder>/content save

- `src/native.rs` writes a function's machine code, `src/tune.rs` puts it in order for a Cortex-A55, `src/written.rs` makes the file,
  `runtime/written.c` loads it. What a line in `native.h` may look like is in `generate.rs` (`hook`): the writer knows no other C.
- `assets/profile.bin` tells the writer how often each part of a function ran in the training races and where calls through
  pointers went: numbers by address, no code. After `make train` and `make calls`: `make profile RPX=<Turbo.rpx>`, then build
  `mk8-redux` again. A function whose parts have changed since is written as if nothing were known of it. `src/place.rs` puts
  code in order by it.
- Small functions stand right where they're called (`join` in `native.rs`), also ones that call others if that ran often in
  training. Their registers 14 to 31 get numbers of their own there. Each value of a register gets its own place, so one that is
  reused for something else doesn't stay in memory because of it. The core's number is in the `Ctx`: `OSGetCoreId` is one load.
- Each thing done for speed has a name (`How` in `native.rs`): `mk8-redux native <Turbo.rpx> written.bin -guess -pairs` leaves
  those out. With `traces` it also writes down how often each stretch of code ran and its cycles.
- The program and `written.bin` must come from the same sources: another list of functions done by hand, or other lines in
  `native.h`, and the program refuses the file. So a new version needs the setup again, or only
  `mk8-redux native <Turbo.rpx> written.bin`. A change to the file, the `Ctx` or how functions call each other: a new `VERSION`
  in both `written.rs` and `written.c`.
- `tools/nocode.py` looks for the game in what goes out; `compile.sh` stops if it finds any.
- `tests/cpu/functions.py written.bin` compares every function with the C one, some 20 minutes (first `mk8-redux native <Turbo.rpx>
  written.bin traces`). With `ONCE=1` and 2 seeds, 12 of 56,617
  differ, one of them only in a not-a-number; not all are explained. `OUT=<folder>` gives parts that run at the same time a folder each. A new one on the list is a fault until shown otherwise.
- `WRITTEN=<file>` makes an ordinary ARM64 build use such a file instead of clang's code.

## R36S

First run on a real one on 25 December 2026, on ArkOS. Its first whole cup ran out of memory at the change to the third race, which
single races never showed, so always test whole cups there. Before a release it needs what the RG DS needs: a cup and 30 starts, and one start
from EmulationStation's own menu.

## Shaders

`assets/shaders.list` says where each of the game's shaders is in the game's own files and what else its text depends on, with
checksums and nothing of the game itself. `tools/makeshaders.c` makes `spirv.pack` with it: on the PC (`scripts/shaders.sh`, seconds)
or, where `engine/` has `spirv.list` and `makeshaders` but there is no `shaders/spirv.pack`, on the handheld's first start. Programs met in the first cup come first in the list.

If `runtime/shader.c` or `runtime/texts.h` changed, the names of the shaders, which are hashes of their texts, change with it: `scripts/shaders.sh play`
plays all of the game for a new list, about an hour, and `tools/plain.py` adds each shader's twin without reflections. `makeshaders` says "other texts than the list says" until then. The texts are put together
in two places that have to do the same: `program_make` and `program_link` in the runtime, `program_texts` in `tools/shaders.h`. A driver change alone doesn't
touch any of it. The log's `render: without` and `no SPIR-V` lines show what was missing.

`assets/shaders.recipes` (`spirv.recipes` in the kit) lists every pipeline those races used. On the first start, and whenever that file or the driver
changes, the handheld makes them all once in a process of its own (`shaders_prepare`), which fills the driver's cache in `shaders/`. If `Recipe`
in `render_vk.c` changes, change `SIZE` in `tools/pack.py` and `tools/recipes.py` too and play again.

## Android

`android/` is the app: `Launcher`, `Builder` (installs, by starting `mk8-redux make`) and `Game`, with `app.c` between it and
the runtime. The runtime is a library there, which `start.c` always loads at the same address, as save states need. What
differs in `runtime/` is under `__ANDROID__`, in `panel_android.h`, or redefined in `android/app.h`. Two things come from
phones' drivers rather than from Android: `passes.h` stands in for dynamic rendering before Vulkan 1.3, and a pipeline with
more uniform blocks than the driver moves gets sets of its own (`own_set`). `OLD_VULKAN=1` plays with both on a PC.

The pack has the forms PCs use too (`makeshaders -all`): a phone pushes 128 or 256 bytes, the handhelds' driver up to 4096. That is
also why `shaders.recipes` isn't in the app: its pipelines are for the handhelds' forms.

`scripts/android/build.sh` makes the `.apk`. Android only updates an app that is signed with the same key: `KEYSTORE=`.

## Byte for byte

Two builds from the same sources, the same `build/calls.txt` and the same `build/train.profdata` are alike. Those two files come from races
that never run quite the same, so two people's builds differ. That is a different order of the code and different guesses at calls, not different behaviour.

## Making a release

1. `scripts/compile.sh <dump> engine`, `scripts/build-driver.sh`, `scripts/build-glslang.sh`, `scripts/build-makeshaders.sh` and
   `scripts/build-first-start.sh`, the last two also with `pc`. For the kit for Windows `scripts/fetch.sh windows` and
   `scripts/build-makeshaders.sh windows`.
2. `python3 tests/first-start.py`: every screen of the first start and of updating, stopping and going on, with stand-ins for the other programs.
3. `scripts/kit.sh`: `bin/`, with the folder for the handhelds and its `.zip`. Nothing in there is made from the game; look through
   `unzip -l bin/*.zip` all the same.
4. `kit/build-release.sh <out dir>`: the window for Windows and Linux, its AppImage, and the `.tar.gz` files that older kits update
   from. On Windows `src/pc.rs` does what `scripts/build.sh` and `first-start -pc` do on Linux: a change to one belongs in the
   other too. Both make the same files, but for `spirv.pack` when their SPIRV-Tools differ (`SPIRV_TOOLS=` in
   `scripts/build-makeshaders.sh pc` takes the same sources) and the order in it.
   `APK=` puts the Android app with them.

The handheld (`scripts/update-handheld.sh`), the app and the kit update from the latest release, so its files keep these names:
`mk8-redux-handheld-<version>-aarch64.zip`, one `.apk`, `SHA256SUMS.txt`, and the tag is `v<version>`. `MK8_REDUX_RELEASES=`
is another address to look at, to try an update out before there is one.
