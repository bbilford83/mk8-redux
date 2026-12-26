#!/usr/bin/env python3
"""tools/plain.py <list>: adds to a list of tools/listshaders.c each program with reflections off as well, so that
nobody has to play the game with that setting to find them: dim 9 of ShaderKey for texture 0 where that is a cube. The
light on karts and courses is a cube too, but always texture 1 or 2."""
import struct, sys
HEAD, SOURCE, STAGE, KEY, WHICH = 48, 64, 32, 324, 16     # sizes of those in shaders.h and ShaderKey
d = open(sys.argv[1], "rb").read()
h = list(struct.unpack("<12I", d[:HEAD]))
at = HEAD + h[2] * SOURCE + h[3] * STAGE
if len(d) != at + h[5] * KEY + h[6] * WHICH: sys.exit("plain.py: not a list of this version")
keys = [d[at + i * KEY:at + (i + 1) * KEY] for i in range(h[5])]; at += h[5] * KEY
programs = [struct.unpack("<4H2I", d[at + i * WHICH:at + (i + 1) * WHICH]) for i in range(h[6])]
number = {k: i for i, k in enumerate(keys)}; there = {p[:4] for p in programs}; more = []
for v, p, kv, kp, *_ in programs:
    if keys[kp][0] not in (3, 8): continue
    off = b"\t" + keys[kp][1:]
    if off not in number: number[off] = len(keys); keys.append(off)
    if (v, p, kv, number[off]) not in there: there.add((v, p, kv, number[off])); more.append((v, p, kv, number[off], 0, 0))
h[5] = len(keys); h[6] += len(more)
open(sys.argv[1], "wb").write(struct.pack("<12I", *h) + d[HEAD:HEAD + h[2] * SOURCE + h[3] * STAGE] + b"".join(keys) + b"".join(struct.pack("<4H2I", *p) for p in programs + more))
print(len(more), "programs with reflections off")
