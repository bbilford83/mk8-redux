#!/usr/bin/env python3
"""nocode.py <image.bin> <program>...: makes sure that programs hold none of the game.

Every 16 bytes of the game's code and every 64 of its data, from each word on, are looked for in the program at every
place, also with each word turned round. Zeros and tables that only count don't matter: a piece has 3 different
words and 3 different steps between them, and a quarter of its words at least aren't zero. In a handheld's program (GAME=written) each of the game's functions, f_<address> or o_<address>, must be one
stopping instruction, but for those that runtime/ has under that name.
"""
import pathlib, re, struct, sys
import numpy as np

def sections(d):
    at = 0
    while at < len(d):
        address, size, stored = struct.unpack_from('<3I', d, at)
        yield address, d[at + 12:at + 12 + stored]
        at += 12 + stored
def hashes(words, n):                              # of n words from each on
    h = np.zeros(len(words) - n + 1, np.uint64)
    for i in range(n): h = (h ^ words[i:len(words) - n + 1 + i].astype(np.uint64)) * np.uint64(0x9e3779b97f4a7c15); h ^= h >> np.uint64(29)
    return h
def told(words, n):                                # those with 3 different words at least, and as many steps from one to the next
    w = np.lib.stride_tricks.sliding_window_view(words, n)
    several = lambda w: (np.diff(np.sort(w, axis=1), axis=1) != 0).sum(1) >= 2
    return several(w) & several(np.diff(w, axis=1)) & ((w != 0).sum(1) >= n // 4)
def found(game, program, n):
    out = []
    for turn in ('<u4', '>u4'):
        g = np.frombuffer(game[:len(game) & ~3], turn)
        if len(g) < n: continue
        known = np.unique(hashes(g, n)[told(g, n)])
        for off in range(4):
            p = np.frombuffer(program[off:off + (len(program) - off & ~3)], '<u4')
            h = hashes(p, n); i = np.searchsorted(known, h); i[i == len(known)] = 0
            for k in np.nonzero((known[i] == h) & told(p, n))[0]: out.append(int(k) * 4 + off)
    return sorted(out)
def symbols(d):
    shoff, = struct.unpack_from('<Q', d, 0x28); n, = struct.unpack_from('<H', d, 0x3c)
    s = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + 64 * i) for i in range(n)]
    for t in s:
        if t[1] != 2: continue
        names = s[t[6]][4]
        for at in range(t[4], t[4] + t[5], 24):
            name, info, other, section, value, size = struct.unpack_from('<IBBHQQ', d, at)
            if 0 < section < n: yield d[names + name:d.index(b'\0', names + name)].decode(), s[section][4] + value - s[section][3]

root = pathlib.Path(__file__).resolve().parents[1]
own = set(re.findall(r'FN\((f_[0-9a-f]{8})\)', ''.join(f.read_text() for f in root.glob('runtime/*.c'))))
bad = 0
image = open(sys.argv[1], 'rb').read()
for path in sys.argv[2:]:
    d = open(path, 'rb').read(); hits = []
    for address, game in sections(image): hits += [(address, h) for h in found(game, d, 4 if 0x02000000 <= address < 0x10000000 else 16)]
    names = {n: at for n, at in symbols(d) if re.fullmatch(r'[fo]_0[0-9a-f]{7}', n) and n != 'f_02000000'}
    whole = [n for n, at in names.items() if n not in own and d[at:at + 4] != b'\0\0\x20\xd4']
    print(f'{path}: {len(d)} bytes, {len(hits)} pieces of the game; {len(names)} of its functions named, {len(whole)} with code')
    for address, h in hits[:20]: print(f'  at {h:#x}, from the part at {address:#x}: {d[h:h + 32].hex(" ", 4)}')
    if whole: print('  ', *whole[:20])
    bad += len(hits) + len(whole)
sys.exit(bad > 0)
