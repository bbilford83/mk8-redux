#!/usr/bin/env python3
"""objflow.py <objflow.byaml> <out>: the game's distance settings for a small screen.

Sizes are parts of the screen's height. Simpler models (Lod1, Lod2) come at 4 times the
size, but not above a quarter of the screen. Things vanish (Lod_NoDisp) at twice the
size, as our picture is half the console's, and only if that was tiny (2 % or less) and
karts don't react to them: the big values belong to roads, walls and obstacles."""
import struct, sys
d = bytearray(open(sys.argv[1], 'rb').read())
u32 = lambda o: struct.unpack_from('>I', d, o)[0]
real = lambda o: struct.unpack_from('>f', d, o)[0]
assert d[:2] == b'BY'
keys = u32(4)
names = [d[keys + u32(keys + 4 + 4 * i):].split(b'\0', 1)[0].decode() for i in range(u32(keys) & 0xffffff)]
root = next(o for o in (u32(12), u32(16)) if o and d[o] in (0xc0, 0xc1))
count = lambda o: u32(o) & 0xffffff
items = lambda o: o + 4 + (count(o) + 3 & ~3)
changed = {}
assert d[root] == 0xc0
for i in range(count(root)):
    o = u32(items(root) + 4 * i)
    at = {names[u32(o + 4 + 8 * k) >> 8]: o + 8 + 8 * k for k in range(count(o))}
    kart = u32(at['Kart']); reacts = any(u32(items(kart) + 4 * k) for k in range(count(kart)))
    for k in ('Lod1', 'Lod2'): changed[at[k]] = max(real(at[k]), min(4 * real(at[k]), 0.25))
    if real(at['Lod_NoDisp']) <= 0.02 and not reacts: changed[at['Lod_NoDisp']] = 2 * real(at['Lod_NoDisp'])
n = sum(real(o) != struct.unpack('>f', struct.pack('>f', v))[0] for o, v in changed.items())
for o, v in changed.items(): struct.pack_into('>f', d, o, v)
open(sys.argv[2], 'wb').write(d); print(n, 'settings changed')
