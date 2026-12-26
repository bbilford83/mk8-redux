#!/usr/bin/env python3
"""Compares whole written functions with the C compiler's, see functions.c.

functions.py <written code> [files, as 0-3,17] [seeds]: the functions of build/gen/code<file>.c.
The C is compiled without optimising, for gcc otherwise swaps a sum's operands and leaves out conversions, which shows in
what comes out of not-a-numbers. Loads and stores of singles are the console's: they leave a not-a-number's bits alone.
Needs `mk8-redux translate ... build/gen` and `mk8-redux native ... <written code>`.
"""
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GEN, OUT = ROOT / "build/gen", Path(os.environ.get("OUT", ROOT / "build/functions"))
written, files, seeds = Path(sys.argv[1]).resolve(), sys.argv[2] if len(sys.argv) > 2 else "0-131", sys.argv[3] if len(sys.argv) > 3 else "8"
OUT.mkdir(parents=True, exist_ok=True)
CC = ["aarch64-linux-gnu-gcc", "-std=gnu11", "-ffp-contract=off", "-fno-strict-aliasing", "-fno-stack-protector", "-march=armv8-a", "-w",
      "-I", str(ROOT / "runtime"), "-I", str(GEN)]
CONSOLE = """#include "code.h"
INLINE double load(u32 b) { u64 v = (u64)(b >> 31) << 63 | 0x7ffull << 52 | (u64)(b & 0x7fffff) << 29; double d; memcpy(&d, &v, 8); return (b & 0x7fffffff) > 0x7f800000 ? d : lfs_(b); }
INLINE u32 store(double d) { u64 v; memcpy(&v, &d, 8); return d != d ? (u32)(v >> 63) << 31 | 0x7f800000 | (u32)(v >> 29 & 0x7fffff) : stfs_(d); }
#define KEEP(x) was_.x = c->x;
extern Ctx *before;
#undef DCBZ
#define DCBZ(a) do { for (u32 i = 0, z = (a) & ~31u; i < 32; i += 8) *(volatile u64 *)(m + z + i) = 0; } while (0)   // a fault in memset stops QEMU
#undef LFS
#undef STFS
#define LFS(a) load(get_32(m, a))
#define STFS(a, v) put_32(m, a, store(v))
"""
# ONCE=1: a * c + b of singles is rounded once, as the console does, where the C rounds to a double and then a single.
if "ONCE" in os.environ: CONSOLE += """#define ONE_(x) ((double)(float)(x) == (x))
#define SINGLE_FMA(a, b, d) (ONE_(a) && ONE_(b) && ONE_(d) ? (double)__builtin_fmaf(a, b, d) : SINGLE(__builtin_fma(a, b, d)))
"""
def sh(*cmd): return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True).stdout

entries = [int(a, 16) for a in re.findall(r"^\{(0x[0-9a-f]+)u, f_", (GEN / "entries.c").read_text(), re.M)] + [0x02000000]
entries = sorted(set(entries))
(OUT / "stubs.s").write_text(".text\n" + "".join(f".global f_{a:08x}\nf_{a:08x}: movz w17,#{a & 0xffff}\nmovk w17,#{a >> 16},lsl #16\nb stub\n" for a in entries))
(OUT / "stubs.c").write_text('#include "code.h"\nconst struct { u32 address; Fn *code; } stand_ins[] = {' + "".join(f"{{{a}u,f_{a:08x}}},\n" for a in entries) + f"}};\nconst u32 stand_in_count = {len(entries)};\n" +
    (GEN / "hand.c").read_text().split("};\n", 1)[1])   # and its list of hooks
sh(*CC, "-c", OUT / "stubs.s", "-o", OUT / "stubs.o")
sh(*CC, "-c", OUT / "stubs.c", "-o", OUT / "table.o")
sh(*CC, "-O1", "-c", ROOT / "tests/cpu/functions.c", "-o", OUT / "functions.o")
sh(*CC, "-O1", "-c", ROOT / "runtime/written.c", "-o", OUT / "written.o")

# With `singles`, both halves of a pair come from one host address, as the fields AT finds do: the second doesn't wrap at
# 4 GiB. In the C it does. WRAP=1 is for files written without `singles`.
def pairs(text):
    # Written code does these two itself.
    text = text.replace("CALL(f_c0008c78);", "c->r[3]=c->core;").replace("CALL(f_c0008f78);", "")
    if "WRAP" in os.environ: return text
    def one(m):
        if "(e+" not in m[3]: return m[0]
        far = int(m[2], 16)
        return "{EA e=" + (f"AT({m[1]},{far - (far >> 31 << 32)});" if "=e;" not in m[3] and (far < 1 << 31 or m[1] in ("r1_", "R(1)")) else f"(u32)({m[1]}+{m[2]});") + m[3]
    return re.sub(r"\{u32 e=(r\d+_|R\(\d+\))\+(0x[0-9a-f]+)u;((?: *[^;{}]*P[LS]_\w+\([^;{}]*;)+[^{}]*)", one, text)
# Functions that stand in others (`native ... join traces` lists them) do so in the reference too: called, but the Ctx
# keeps from it only what its `return` puts there, and it isn't a call to a stand-in. A later call or the caller's own
# caller may find that in the Ctx without this function knowing of it.
joined, nested, body = {}, {}, {}             # nested: what stands in one that itself stands in another
if written.with_suffix(".joined").exists():
    for i, a, b in re.findall(r"^(in )?(\w+) (\w+)$", written.with_suffix(".joined").read_text(), re.M): (nested if i else joined).setdefault(a, set()).add(b)
    for f in GEN.glob("code*.c"): body |= dict(re.findall(r"^FN\([fo]_([0-9a-f]{8})\) (\{.*?^\})", pairs(f.read_text()), re.M | re.S))
# The compiler's helpers that end by going on to the next one: all of them in one.
whole = {}
for a in joined:
    text = body[a]
    while (m := re.search(r"TAIL\(f_(\w{8})\);(\s*\})+$", text)) and m[1] in joined[a]:
        joined[a].remove(m[1]); text = whole[a] = text[:m.start()] + body[m[1]] + m[0][m[0].index(";") + 1:]
def gives(text): return re.sub(r"\{((?:c->[^;{}]*; )+)return;\}", lambda m: "{" + m[1] + re.sub(r"c->(\S+?)=[^;]*;", r"before->\1=c->\1;", m[1]) + "return;}", text)
def back(text): return re.sub(r"(\S+?)=(c->\S+);", r"\2=\1;", text)      # what it gave stays there
def calls(f, inner=()): return inner or re.search(r"CALLR\(|TAILR?\(|SPIN|CALL\(f_(?!" + "|".join(inner or ["-"]) + ")", body[f])
def join(text, inner):
    # What those that call others find and leave in the Ctx stays there.
    return re.sub(r"\{([^{}]*)CALL\(f_(\w{8})\);([^{}]*)\}", lambda c: c[0] if c[2] not in inner else f"{{{c[1]}CALL(r_{c[2]});{c[3]}}}" if calls(c[2], nested.get(c[2])) else
        f"{{Ctx was_=*c; before=&was_; {c[1]}CALL(r_{c[2]});{c[3]} KEEP(reserved) KEEP(reserved_value) before=0; *c=was_;{back(c[3])}}}", text) if inner else text
def test(n):
    # The functions get other names, so that calls between them reach the stand-ins too.
    text = (GEN / f"code{n:03}.c").read_text()
    names = [int(a, 16) for a in re.findall(r"^FN\([fo]_([0-9a-f]{8})\) \{", text, re.M)]
    text = pairs(text)
    text = re.sub(r"^FN\([fo]_([0-9a-f]{8})\) \{.*?^\}", lambda m: join(m[0][:m[0].index("{")] + whole[m[1]] if m[1] in whole else m[0], joined.get(m[1], ())), text, flags=re.M | re.S)
    used = sorted(set(re.findall(r"CALL\(r_([0-9a-f]{8})\)", text)))
    assert len(used) == len(set().union(*(joined.get("%08x" % a, set()) for a in names))), n
    if used:
        # In others: by names of their own, for there simple ones stand in them.
        deep = sorted(set().union(*(nested.get(b, set()) for b in used)))
        text = text.replace("CALL(r_", "CALL(q_")
        text = text.replace('#include "locals.h"\n', '#include "locals.h"\n' + "".join(f"static FN(r_{b}) {gives(body[b])}\n" for b in deep) + "".join(f"static FN(q_{b}) {(str if calls(b, nested.get(b)) else gives)(join(body[b], nested.get(b, ())))}\n" for b in used), 1)
    if "ONCE" in os.environ: text = re.sub(r"SINGLE\((-?)\(?FMADD\(([^,()]*),([^,()]*),([^,()]*)\)\)?\)", r"\1SINGLE_FMA(\2,\3,\4)", re.sub(r"SINGLE\((-?)\(?FMSUB\(([^,()]*),([^,()]*),([^,()]*)\)\)?\)", r"\1SINGLE_FMA(\2,\3,-\4)", text))
    text = re.sub(r"^FN\([fo]_([0-9a-f]{8})\) \{", r"FN(t_\1) {", text, flags=re.M)
    source, program = OUT / f"t{n}.c", OUT / f"t{n}{'j' * bool(joined)}{'o' * ('ONCE' in os.environ)}"
    if not program.exists():
        source.write_text(CONSOLE + text + "const struct { u32 address; Fn *code; } tested[] = {" + "".join(f"{{{a}u,t_{a:08x}}}," for a in names) + "{0,0}};\n")
        sh(*CC, "-O0", "-static", source, *(OUT / f"{o}.o" for o in ("functions", "written", "stubs", "table")), "-lm", "-o", program)
        if "KEEP" not in os.environ: source.unlink()
    r = subprocess.run(["qemu-aarch64-static", program, written, GEN / "image.bin", "1", seeds], capture_output=True, text=True)
    if r.returncode == 0 and "KEEP" not in os.environ: program.unlink()   # KEEP=1: the next run is much faster
    return n, r.returncode, r.stdout
wanted = [i for part in files.split(",") for i in range(int(part.split("-")[0]), int(part.split("-")[-1]) + 1)]
total, bad = {}, 0
with ThreadPoolExecutor(3) as pool:
    for n, code, text in pool.map(test, wanted):
        lines = text.splitlines()
        print(f"code{n:03}: {lines[-1] if lines else ''}" + (f" (stopped with {code})" if code else ""), flush=True)
        for l in lines[:-1]: print("  " + l)
        bad += code != 0
        if code == 0:
            for name, v in re.findall(r"([a-zA-Z][a-zA-Z ]*) (\d+)", lines[-1]): total[name.strip()] = total.get(name.strip(), 0) + int(v)
print("all:", ", ".join(f"{k} {v}" for k, v in total.items()))
sys.exit(bad or total.get("wrong", 0) > 0)
