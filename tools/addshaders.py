#!/usr/bin/env python3
"""tools/addshaders.py <list> <more.list> <out.list>: adds what a later listshaders run found to the list that ships,
so that not all races have to be played again. The new ones count as first. Then makeshaders -learn <out.list>."""
import struct, sys
HEAD, SOURCE, STAGE, WHICH = 48, 64, 32, 16      # of the structs in shaders.h
def read(name):
    d = open(name, "rb").read(); h = list(struct.unpack_from("<12I", d))
    _, _, files, stages, _, keys, programs, *_ = h
    rest = len(d) - HEAD - files * SOURCE - stages * STAGE - programs * WHICH
    if h[0] != 0x4c534b4d or h[1] != 1 or keys == 0 or rest % keys: sys.exit(f"addshaders.py: {name} is of another version")
    at = HEAD; parts = []
    for n, size in (files, SOURCE), (stages, STAGE), (keys, rest // keys), (programs, WHICH):
        parts.append([d[at + i * size:at + (i + 1) * size] for i in range(n)]); at += n * size
    return h, parts
(h, a), (g, b) = read(sys.argv[1]), read(sys.argv[2])
if h[10] != g[10] or len(a[2][0]) != len(b[2][0]): sys.exit("addshaders.py: made with other settings")
def add(to, x):
    if x not in to: to.append(x)
    return to.index(x)
file_of = [add(a[0], x) for x in b[0]]
# A stage is the same if its checksum is: the same shader may have been found in another file.
kinds = [a[1][:h[4]], a[1][h[4]:]]; was = len(kinds[0]); stage_of = []
for i, x in enumerate(b[1]):
    to = kinds[i >= g[4]]; same = [k for k, y in enumerate(to) if y[:8] == x[:8] and y[16:20] == x[16:20]]
    if not same: to.append(x[:8] + struct.pack("<I", file_of[struct.unpack_from("<I", x, 8)[0]]) + x[12:]); same = [len(to) - 1]
    stage_of.append(same[0])
key_of = [add(a[2], x) for x in b[2]]
# Pixel shaders follow the vertex shaders in the list: see where the numbers of a program point.
more = len(kinds[0]) - was
def moved(x): v, p, *r = struct.unpack("<4H2I", x); return struct.pack("<4H2I", v, p + more, *r)
programs = [moved(x) for x in a[3]]; known = {x[:8] for x in programs}; new = []
for x in b[3]:
    v, p, k, l, _, _ = struct.unpack("<4H2I", x)
    y = struct.pack("<4H2I", stage_of[v], stage_of[p] + len(kinds[0]), key_of[k], key_of[l], 0, 0)
    if y[:8] not in known: known.add(y[:8]); new.append(y)
programs[h[7]:h[7]] = new
h[2:8] = len(a[0]), len(kinds[0]) + len(kinds[1]), len(kinds[0]), len(a[2]), len(programs), h[7] + len(new)
open(sys.argv[3], "wb").write(struct.pack("<12I", *h) + b"".join(a[0] + kinds[0] + kinds[1] + a[2] + programs))
print(len(new), "more programs,", more, "vertex shaders,", len(kinds[1]) - len(a[1]) + was, "pixel shaders")
