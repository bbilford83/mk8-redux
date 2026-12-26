#!/usr/bin/env python3
"""tools/recipes.py <out.recipes> <recipes>...: the pipelines met (RECIPES in render_vk.c), each once, those of the first
files first: shaders_prepare makes them in this order."""
import sys
SIZE = 768                                     # of Recipe in render_vk.c
each = {}
for name in sys.argv[2:]:
    met = open(name, "rb").read()
    if len(met) % SIZE: sys.exit(f"recipes.py: {name} is of another version")
    for i in range(0, len(met), SIZE): each[met[i:i + SIZE]] = 1
open(sys.argv[1], "wb").write(b"".join(each))
print(len(each), "pipelines")
