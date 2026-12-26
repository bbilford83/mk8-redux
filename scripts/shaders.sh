#!/bin/bash
# scripts/shaders.sh: makes the game's shaders from its files on this PC, in seconds, to build/spirv.pack with
# build/spirv.recipes, from which the handheld gets them ready on its first start. Then run scripts/kit.sh again.
# Without this step the handheld makes them itself on the first start. Needs what scripts/build-makeshaders.sh needs.
# scripts/shaders.sh play [course...]: only after a change to the shaders' texts or to what is drawn: plays the game on this
# PC, about an hour for all of it, and makes a new assets/shaders.list and assets/shaders.recipes. See tools/shaders.py.
set -euo pipefail
cd "$(dirname "$0")/.."
if [ ! -x build/makeshaders-pc ] || [ -n "$(find tools/makeshaders.c tools/shaders.h tools/spirv.cpp runtime/shader.c runtime/shader.h runtime/texts.h -newer build/makeshaders-pc)" ]; then scripts/build-makeshaders.sh pc; fi
if [ "${1:-}" = play ]; then
    shift; python3 tools/shaders.py "$@"
    gcc -O2 -std=gnu11 -w tools/listshaders.c runtime/shader.c -o build/listshaders
    # the first cup and the menus first
    met=(); recipes=()
    for f in build/shaders/m0 build/shaders/*; do if [ -s "$f/met" ]; then met+=("$f/met"); recipes+=("$f/recipes"); fi; done
    build/listshaders build/new.list build/gen/image.bin build/content "${met[@]}"
    python3 tools/plain.py build/new.list
    build/makeshaders-pc -learn build/new.list build/gen/image.bin build/content
    python3 tools/recipes.py assets/shaders.recipes "${recipes[@]}"
    mv build/new.list assets/shaders.list
fi
build/makeshaders-pc -small assets/shaders.list build/gen/image.bin build/content build/spirv.pack
cp assets/shaders.recipes build/spirv.recipes
