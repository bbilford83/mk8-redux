#!/usr/bin/env python3
"""How often each line of build/gen/code*.c ran in the training races (make train), as `mk8-redux profile` wants it.

profile.py <counts.txt>: a line for each function that ran: its address and its lines' counts, without labels and declarations.
Needs build/gen as it was for the races, build/train.profdata, clang and llvm-cov, both 18.
"""
import re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GEN = ROOT / "build/gen"

def counts(source):
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as folder:
        o = f"{folder}/o"
        subprocess.run(["clang-18", "-O0", "-std=gnu11", "-w", "-fprofile-instr-generate", "-fcoverage-mapping", "-I", ROOT / "runtime", "-I", GEN, "-c", "-o", o, source], check=True)
        text = subprocess.run(["llvm-cov-18", "export", "-format=lcov", o, f"-instr-profile={ROOT}/build/train.profdata"], check=True, capture_output=True, text=True).stdout
    ran, on = {}, False
    for l in text.splitlines():
        if l.startswith("SF:"): on = l.endswith("/" + source.name)
        elif on and l.startswith("DA:"):
            line, n = l[3:].split(",")[:2]
            ran[int(line)] = 0 if int(n) > 1 << 60 else int(n)            # counts of several threads can come out less than 0
    out, now = [], None
    for i, l in enumerate(source.read_text().split("\n"), 1):
        if l.startswith("FN("): now = [l[5:13]]
        elif now is None: continue
        elif l == "}":
            if any(n != "0" for n in now[1:]): out.append(" ".join(now))
            now = None
        elif not re.match(r"L[0-9a-f]{8}:;$|  (u32|double) [rfg]\d+_=|  STATE;|\s*$", l): now.append(str(ran.get(i, 0)))
    return out

with ThreadPoolExecutor(3) as pool: lines = [l for r in pool.map(counts, sorted(GEN.glob("code*.c"))) for l in r]
Path(sys.argv[1]).write_text("\n".join(sorted(lines)) + "\n")
