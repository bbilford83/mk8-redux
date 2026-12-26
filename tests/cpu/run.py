#!/usr/bin/env python3
"""Checks translated instructions against PowerPC run by QEMU.

Takes instruction words from the game's own code (build/cpu/text.bin), runs
each from random states, and compares registers, flags and memory. QEMU has no
paired singles, so those are checked against exact arithmetic done here.

A record is 1 KiB: r0-31, f0-31, CR, XER, then 256 bytes of memory at 512 and
the registers' second halves at 768.
"""
import collections, math, random, struct, subprocess, sys
from fractions import Fraction
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/cpu"
BASE = 0x20000000
WORDS, STATES = 40, 4
rng = random.Random(8)

text = (OUT / "text.bin").read_bytes()
unique = collections.defaultdict(set)
for (w,) in struct.iter_unpack(">I", text[: len(text) & ~3]):
    op, x = w >> 26, w >> 1 & 0x3FF
    if op in (59, 63) and x & 31 >= 18: x &= 31
    if op == 4 and (x & 31 >= 18 or 10 <= x & 31 <= 15): x &= 31
    if op not in (4, 19, 31, 59, 63): x = w >> 12 & 7 if op in (56, 60) else 0
    if op == 59 or op == 63 or op == 31 or op == 4 or op == 19 or op in range(7, 62):
        unique[op, x].add(w)

PAIRED = {4, 56, 60}
SKIP = {(16, 0), (17, 0), (18, 0), (19, 16), (19, 528), (31, 339), (31, 467), (31, 4)}
DLOAD = set(range(32, 56)) | {56, 60}
XMEM = {20, 23, 55, 87, 119, 279, 311, 343, 375, 151, 183, 215, 247, 407, 439, 534, 662, 535, 567, 663, 695,
        983, 150, 1014, 54, 86, 599, 631, 727, 759}
INTS = [0, 1, 2, 31, 32, 33, 63, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0x8000, 0x7FFF, 0xFF]

def integer(): return rng.choice(INTS) if rng.random() < .4 else rng.getrandbits(rng.choice([8, 16, 32]))
def single(special=True):
    r = rng.random()
    if special and r < .12: return rng.choice([0., -0., 1., -1., math.inf, -math.inf, math.nan, 2.0**31, -2.0**31, .5, 1.5, 2.5])
    return struct.unpack("f", struct.pack("f", rng.choice([-1, 1]) * rng.random() * 2.0 ** rng.randint(-20, 34) if r < .9 else rng.random() * 2.0 ** rng.randint(-148, -126)))[0]
def to_single(v):
    try: return struct.unpack("f", struct.pack("f", v))[0]
    except OverflowError: return math.copysign(math.inf, v)

tests = []   # (word, key)
records = []
for key, words in sorted(unique.items()):
    op, x = key
    if key in SKIP: continue
    words = sorted(words); rng.shuffle(words)
    for w in words[:WORDS]:
        d, a, b = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31
        memory = op in DLOAD or (op == 31 and x in XMEM | {597, 725}) or key == (4, 1014)
        indexed = op == 31 and x in XMEM or key == (4, 1014)
        if memory:
            if a == 0 and not indexed: continue
            if indexed and (a == b or b == 0): continue
            if op == 46 and a >= d: continue
            if op == 31 and x == 597 and a >= d: continue
        for _ in range(STATES):
            at = BASE + len(tests) * 1024 + 512
            r = [integer() for _ in range(32)]
            if memory:
                ea = at + (rng.randrange(0, 96) & (~3 if key in ((31, 20), (31, 150)) else ~0))
                if op in (56, 60): off = ((w & 0xFFF) ^ 0x800) - 0x800
                elif op == 31 or op == 4: off = 0
                else: off = ((w & 0xFFFF) ^ 0x8000) - 0x8000
                if indexed and a:
                    r[b] = rng.randrange(64) * 4; r[a] = ea - r[b] & 0xFFFFFFFF
                elif indexed: r[b] = ea
                else: r[a] = ea - off & 0xFFFFFFFF
            # The game only stores singles it has rounded, so stfs is only checked on those.
            f = [single() if op in (4, 52, 53, 59, 60) or key in ((31, 663), (31, 695)) or rng.random() < .5 else rng.uniform(-1, 1) * 2.0 ** rng.randint(-30, 40) for _ in range(32)]
            g = [single() for _ in range(32)]
            mem = bytes(rng.getrandbits(8) for _ in range(256))
            if op in (48, 49, 56) or key in ((31, 535), (31, 567)):
                mem = b"".join(struct.pack(">f", single()) for _ in range(64)) if rng.random() < .7 else mem
            rec = struct.pack(">32I32dII", *r, *f, rng.getrandbits(32), rng.getrandbits(1) << 29).ljust(512, b"\0") + mem + struct.pack(">32d", *g)
            tests.append((w, key)); records.append(rec)

(OUT / "in.bin").write_bytes(b"".join(records))
(OUT / "words.txt").write_text("\n".join(f"{w:08x}" for w, _ in tests))
lines = subprocess.run([ROOT / "target/release/mk8-redux", "emit", OUT / "words.txt"], check=True, capture_output=True, text=True).stdout.split("\n")
# One function per distinct word keeps the compile short.
index = {}
for (w, _), line in zip(tests, lines): index.setdefault(w, line)
(OUT / "tests.c").write_text('#include "ppc.h"\n' + "".join(f"static FN(t_{w:08x}) {{ {l} }}\n" for w, l in index.items())
    + "Fn *const tests[] = {" + ",".join(f"t_{w:08x}" for w, _ in tests) + f"}};\nconst int test_count = {len(tests)};\n")

# The PowerPC side. The tested word never uses LR, so LR parks r31 right after it.
size = len(tests) * 1024
asm = [".globl _start", "_start:"]
for i, (w, (op, _)) in enumerate(tests):
    if op in PAIRED: continue
    t = BASE + i * 1024
    here = [f"lis 31,{t >> 16}", f"ori 31,31,{t & 0xffff}"]
    asm += here + ["bl load", f".long {w:#x}", "mtlr 31"] + here + ["stw 0,0(31)", "mflr 0", "stw 0,124(31)", "bl save"]
asm += [f"lis 4,{BASE >> 16}", f"lis 5,{size >> 16}", f"ori 5,5,{size & 0xffff}",
        "1: li 0,4", "li 3,1", "sc", "cmpwi 3,0", "ble 2f", "add 4,4,3", "subf. 5,3,5", "bgt 1b", "2: li 0,1", "li 3,0", "sc"]
asm += ["load:"] + [f"lfd {n},{128 + n * 8}(31)" for n in range(32)]
asm += ["lwz 0,384(31)", "mtcr 0", "lwz 0,388(31)", "mtxer 0"] + [f"lwz {n},{n * 4}(31)" for n in range(32)] + ["blr"]
asm += ["save:"] + [f"stw {n},{n * 4}(31)" for n in range(1, 31)] + [f"stfd {n},{128 + n * 8}(31)" for n in range(32)]
asm += ["mfcr 0", "stw 0,384(31)", "mfxer 0", "stw 0,388(31)", "blr", '.section .data,"aw"', f'.incbin "{OUT}/in.bin"']
(OUT / "ppc.s").write_text("\n".join(asm) + "\n")

def sh(*cmd, **kw): subprocess.run([str(c) for c in cmd], check=True, **kw)
def qemu():
    sh("clang", "-target", "powerpc-linux-gnu", "-mcpu=750", "-c", OUT / "ppc.s", "-o", OUT / "ppc.o")
    sh("ld.lld", "-Ttext=0x10000000", f"-Tdata={BASE:#x}", OUT / "ppc.o", "-o", OUT / "ppc")
    with open(OUT / "want.bin", "wb") as f: sh("qemu-ppc-static", "-cpu", "750cxe_v3.0", OUT / "ppc", stdout=f)
def build(cc, name, flags, run):
    sh(cc, "-O2", "-ffp-contract=off", *flags, "-I", ROOT / "runtime", OUT / "tests.c", ROOT / "tests/cpu/host.c", "-lm", "-o", OUT / name)
    sh(*run, OUT / name, OUT / "in.bin", OUT / f"{name}.bin")
def written():
    """The recompiler's own machine code: once with all registers in the Ctx, once in the host's."""
    sh(ROOT / "target/release/mk8-redux", "native-words", OUT / "words.txt", OUT / "words.bin", *sys.argv[1:])
    sh("aarch64-linux-gnu-gcc", "-O2", "-static", "-DWRITTEN", "-I", ROOT / "runtime", ROOT / "tests/cpu/host.c", ROOT / "runtime/written.c", "-lm", "-o", OUT / "written")
    for name, kind in (("written", 0), ("written-host", 4)):
        sh("qemu-aarch64-static", OUT / "written", OUT / "in.bin", OUT / f"{name}.bin", OUT / "words.bin", kind)
with ThreadPoolExecutor(3) as pool:
    for job in [pool.submit(qemu), pool.submit(written), pool.submit(build, "gcc", "x64", ["-mfma"], []),
                pool.submit(build, "aarch64-linux-gnu-gcc", "a64", ["-static", "-mcpu=cortex-a35"], ["qemu-aarch64-static"])]:
        job.result()

def frac_single(v):
    """Rounds an exact value to single, halves to even."""
    if v == 0: return 0.0
    n, e = abs(v), 0
    while n >= 2 ** 24: n /= 2; e += 1
    while n < 2 ** 23 and e > -149: n *= 2; e -= 1
    q = n.numerator // n.denominator; rest = n - q
    if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and q & 1): q += 1
    r = math.ldexp(q, e) if e < 105 else math.inf
    return -r if v < 0 else r

def paired(w, key, rec):
    """What a paired-single instruction should leave, or None when an input is not finite."""
    op, x = key
    f = list(struct.unpack(">32d", rec[128:384])); g = list(struct.unpack(">32d", rec[768:1024])); mem = bytearray(rec[512:768])
    d, a, b, c = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31
    cr = struct.unpack(">I", rec[384:388])[0]
    if op in (56, 60):
        kind = {0: ("f", 4), 2: ("B", 1), 3: ("H", 2), 4: ("b", 1), 5: ("h", 2)}[x]
        off = struct.unpack(">I", rec[a * 4:a * 4 + 4])[0] + (((w & 0xFFF) ^ 0x800) - 0x800)
        off = (off & 0x3FF) - 512
        for half, reg in enumerate((f, g)):
            if half and w & 0x8000:
                if op == 56: g[d] = 1.0
                break
            p = off + half * kind[1]
            if op == 56: reg[d] = float(struct.unpack_from(">" + kind[0], mem, p)[0])
            elif kind[0] == "f": struct.pack_into(">f", mem, p, reg[d])
            else:
                lo, hi = {"B": (0, 255), "H": (0, 65535), "b": (-128, 127), "h": (-32768, 32767)}[kind[0]]
                v = reg[d]
                v = 0 if math.isnan(v) else lo if v <= lo else hi if v >= hi else int(v)
                struct.pack_into(">" + kind[0], mem, p, v)
        return f, g, mem, cr
    A, B, C = (f[a], g[a]), (f[b], g[b]), (f[c], g[c])
    F = Fraction
    if x in (0, 32, 64, 96):
        i = x >> 6; p, q = A[i], B[i]
        v = 8 if p < q else 4 if p > q else 2 if p == q else 1
        s = 28 - (d >> 2) * 4
        return f, g, mem, cr & ~(15 << s) | v << s
    moves = {40: lambda i: -B[i], 72: lambda i: B[i], 136: lambda i: -abs(B[i]), 264: lambda i: abs(B[i]),
             528: lambda i: (A[0], B[0])[i], 560: lambda i: (A[0], B[1])[i], 592: lambda i: (A[1], B[0])[i], 624: lambda i: (A[1], B[1])[i],
             23: lambda i: C[i] if A[i] >= 0 else B[i]}
    if x in moves: r = [moves[x](0), moves[x](1)]
    else:
        if not all(map(math.isfinite, A + B + C)) or 0.0 in A + B + C: return None
        S = frac_single
        maths = {10: lambda i: (S(F(A[0]) + F(B[1])), C[1])[i], 11: lambda i: (C[0], S(F(A[0]) + F(B[1])))[i],
                 12: lambda i: S(F(A[i]) * F(C[0])), 13: lambda i: S(F(A[i]) * F(C[1])),
                 14: lambda i: S(F(A[i]) * F(C[0]) + F(B[i])), 15: lambda i: S(F(A[i]) * F(C[1]) + F(B[i])),
                 18: lambda i: S(F(A[i]) / F(B[i])), 20: lambda i: S(F(A[i]) - F(B[i])), 21: lambda i: S(F(A[i]) + F(B[i])),
                 25: lambda i: S(F(A[i]) * F(C[i])), 28: lambda i: S(F(A[i]) * F(C[i]) - F(B[i])), 29: lambda i: S(F(A[i]) * F(C[i]) + F(B[i])),
                 30: lambda i: -S(F(A[i]) * F(C[i]) - F(B[i])), 31: lambda i: -S(F(A[i]) * F(C[i]) + F(B[i])),
                 26: lambda i: to_single(1 / math.sqrt(B[i])) if B[i] > 0 else math.nan}
        r = [maths[x](0), maths[x](1)]
    f[d], g[d] = r
    return f, g, mem, cr

want = (OUT / "want.bin").read_bytes()
assert len(want) == len(records) * 1024, f"QEMU wrote {len(want)} of {len(records) * 1024} bytes"
def same(p, q, loose):
    if p == q or (math.isnan(p) and math.isnan(q)): return True
    return loose and (abs(p - q) <= abs(q) / 256 or not math.isfinite(p) or not math.isfinite(q))
failed = False
for name in ("x64", "a64", "written", "written-host"):
    got = (OUT / f"{name}.bin").read_bytes(); bad = collections.defaultdict(list); checked = collections.Counter(); tiny = 0
    for i, (w, key) in enumerate(tests):
        if got[i * 1024 + 395]: print(f"  {w:08x} not supported"); failed = True; continue
        mine, ref, rec = got[i * 1024:][:1024], want[i * 1024:][:1024], records[i]
        if key[0] in PAIRED and key != (4, 1014):
            e = paired(w, key, rec)
            if e is None: continue
            ref = rec[:128] + struct.pack(">32d", *e[0]) + struct.pack(">I", e[3]) + rec[388:512] + bytes(e[2]) + struct.pack(">32d", *e[1])
        elif key[0] in PAIRED: continue
        if key in ((31, 459), (31, 491)):
            p, q = (struct.unpack_from(">I", rec, (w >> s & 31) * 4)[0] for s in (16, 11))
            if q == 0 or (p == 0x80000000 and q == 0xFFFFFFFF): continue
        checked[key] += 1
        loose = key in ((59, 24), (63, 26), (4, 24), (4, 26))
        fa, fb = struct.unpack(">32d", mine[128:384]), struct.unpack(">32d", ref[128:384])
        if key in ((63, 15), (63, 14)):   # only the low word is defined
            k = w >> 21 & 31; ok = mine[132 + k * 8:136 + k * 8] == ref[132 + k * 8:136 + k * 8]
            fa = fb = ()
        else: ok = True
        if key[0] in PAIRED: fa += struct.unpack(">32d", mine[768:]); fb += struct.unpack(">32d", ref[768:])
        ok = ok and mine[:128] == ref[:128] and mine[384:388] == ref[384:388] and mine[512:768] == ref[512:768]
        ok = ok and (mine[388] ^ ref[388]) & 0x20 == 0
        if ok and not all(same(p, q, loose) for p, q in zip(fa, fb)):
            # Singles computed in double then rounded may differ in the last bit.
            off = [(p, q) for p, q in zip(fa, fb) if not same(p, q, loose)]
            if key[1] in (14, 15, 28, 29, 30, 31) and all(abs(p - q) <= abs(q) * 2.0 ** -23 for p, q in off): tiny += 1
            else: ok = False
        if not ok: bad[key].append(i)
    print(f"{name}: {sum(checked.values())} checks over {len(checked)} instructions, {sum(map(len, bad.values()))} wrong, {tiny} off by one bit in rounding")
    for key, ids in sorted(bad.items()):
        failed = True; i = ids[0]
        print(f"  {key}: {len(ids)}/{checked[key]}  e.g. {tests[i][0]:08x} test {i}: {index[tests[i][0]]}")
sys.exit(failed)
