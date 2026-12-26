#!/usr/bin/env python3
"""tools/pack.py <spirv folder> <out.pack>: all .spv files in one, for packed() in render_vk.c. spirv-opt
makes them a quarter of their size first; its results stay in <spirv folder>.small. The pipelines met on the way,
<spirv folder>/recipes, go to <out>.recipes, each once: see shaders_prepare in render_vk.c."""
import concurrent.futures, os, struct, subprocess, sys
folder, small = sys.argv[1].rstrip("/"), sys.argv[1].rstrip("/") + ".small"
os.makedirs(small, exist_ok=True)
names = sorted(n for n in os.listdir(folder) if n.endswith(".spv"))
def shrink(n):
    to = f"{small}/{n}"
    if not os.path.exists(to):
        subprocess.run(["nice", "spirv-opt", "--strip-debug", "-Os", f"{folder}/{n}", "-o", to + ".part"], check=True)
        os.rename(to + ".part", to)
    return open(to, "rb").read()
with concurrent.futures.ThreadPoolExecutor(6) as pool: data = list(pool.map(shrink, names))
at, index = 8 + 16 * len(names), b""
for n, d in zip(names, data): index += struct.pack("<QII", int(n[:-4], 16), at, len(d)); at += len(d)
with open(sys.argv[2] + ".part", "wb") as f: f.write(struct.pack("<II", 0x4B505653, len(names)) + index + b"".join(data))
os.rename(sys.argv[2] + ".part", sys.argv[2])   # a game may be reading the old one
print(len(names), "shaders,", at >> 20, "MiB")
if os.path.exists(folder + "/recipes"):
    SIZE = 768                                 # of Recipe in render_vk.c
    met = open(folder + "/recipes", "rb").read()
    if len(met) % SIZE: sys.exit("pack.py: recipes are of another version, delete " + folder + "/recipes")
    have = {int(n[:-4], 16) for n in names}
    each = [r for r in dict.fromkeys(met[i:i + SIZE] for i in range(0, len(met), SIZE)) if have.issuperset(struct.unpack_from("<QQ", r))]
    with open(sys.argv[2].removesuffix(".pack") + ".recipes", "wb") as f: f.write(b"".join(each))
    print(len(each), "pipelines")
