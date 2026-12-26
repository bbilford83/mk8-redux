#!/usr/bin/env python3
"""tools/shaders.py [course...]: races on this PC, by itself and without a window, so that every shader is met
and its SPIR-V made in build/spirv, which goes on the handheld as spirv.pack. Needs the PC build, a Vulkan driver
and glslangValidator (Ubuntu package glslang-tools).

A course is <m or s><cup 0-3><course 0-3>: m the upper row of cups, s the lower. m0 without a course is the whole
Grand Prix, with its results and prize giving. All 32 courses and all 8 Grands Prix without any.
What each was made from goes to build/shaders/<course>/met, for tools/listshaders.c, and its pipelines to recipes there.
TRAIN=1: with build/train/mk8 and the handheld's settings, for the compiler's profile (make train).
SECONDS=125 a race, JOBS=4 at once: about an hour for all with those. Cups are opened in a save made for this alone.
"""
import concurrent.futures, os, re, shutil, struct, subprocess, sys, time, zlib
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
BIN, IMAGE, CONTENT, WORK = "build/x64/mk8", "build/gen/image.bin", "build/content", "build/shaders"
SECONDS, JOBS = int(os.environ.get("SECONDS", 125)), int(os.environ.get("JOBS", 4))
TRAIN = os.environ.get("TRAIN") == "1"
if TRAIN: BIN = "build/train/mk8"
KEYS = dict(a=305, b=304, up=544, down=545, left=546, right=547)
if not os.path.exists(BIN): sys.exit("shaders.py: build/x64/mk8 is missing: scripts/compile.sh <game> pc")
if not shutil.which("glslangValidator"): sys.exit("shaders.py: glslangValidator is missing (Ubuntu package glslang-tools)")
courses = sys.argv[1:] or [f"{r}{c}{n}" for n in ["", 0, 1, 2, 3] for r in "ms" for c in range(4)]
for t in courses:
    if len(t) not in (2, 3) or t[0] not in "ms" or any(n not in "0123" for n in t[1:]): sys.exit(f"shaders.py: no course {t}")

def start(folder, seconds, **more):
    env = dict(os.environ, HIDDEN="1", VULKAN="libvulkan.so.1", SPIRV="build/spirv", RECIPES=folder + "/recipes", SHADER_LIST=folder + "/met", SCALE="0.5", HALF_RATE="1", LIGHTS_EVERY="4",
               TALL="1.33333", DYNRES="auto", TEX_MAX="512", PARTICLES="1", INTERPOLATE="1", KART_FAR="1000", KART_LOD="0.08", SECONDS_MAX=str(seconds), **more)
    if TRAIN: env.update(SCALE="1", HALF_RATE="0", INTERPOLATE="0", TEX_MAX="1024", GLOW_EVERY="2", HIDE="4", OWN_WALKS="1", HELPS="1", SOLO="60", COPY_DRAWS="1",
                         VERTEX_WAIT="2", LATE_SIGNAL="1", SCREEN_SIZE="640x480", LLVM_PROFILE_FILE=folder + "/profraw")
    return subprocess.Popen(["nice", BIN, IMAGE, CONTENT, folder + "/save"], env=env, stdin=subprocess.DEVNULL,
                            stdout=open(folder + "/log", "w"), stderr=subprocess.STDOUT)

def open_save():
    """A new save as the game makes it, with all cups open."""
    folder = WORK + "/new"
    shutil.rmtree(folder, ignore_errors=True); os.makedirs(folder + "/save")
    start(folder, 20).wait()
    d = bytearray(open(folder + "/save/userdata.dat", "rb").read())
    d[0x1a70:0x1a78] = b"\3" * 8
    d[0x38:0x3c] = zlib.crc32(d[0x48:]).to_bytes(4, "big")
    return bytes(d)

def race(t):
    folder = f"{WORK}/{t}"
    shutil.rmtree(folder, ignore_errors=True); os.makedirs(folder + "/save")
    open(folder + "/save/userdata.dat", "wb").write(save)
    os.mkfifo(folder + "/pad")
    game = start(folder, SECONDS if t[2:] else 430 if TRAIN else 1080, AUTO="1", PAD=folder + "/pad")
    pad = open(folder + "/pad", "wb", buffering=0)
    def key(k, down): pad.write(struct.pack("qqHHi", 0, 0, 1, KEYS[k], down) + struct.pack("qqHHi", 0, 0, 0, 0, 0))
    # Title, single player, Grand Prix, its class, driver, kart, tires, glider; the cup, start; then A every second.
    # Or title, single player, VS race, its settings, driver, kart; the cup, the course, start; then A held to drive.
    right = lambda n: [(1, "right")] * int(n)
    cup = ([(3, "down")] if t[0] == "s" else [(3, None)]) + right(t[1]) + [(1, "a"), (1, None)]
    if t[2:]: steps = [(14, "a"), (5, "down"), (1, "down"), (1, "a"), (3.5, "a"), (3.5, "a"), (3, "a"), (3, "a"), (3, "a")] + cup + right(t[2]) + [(1.5, "a"), (2.5, "a")]
    else: steps = [(14, "a"), (5, "a"), (3.5, "a"), (3.5, "a"), (3, "a"), (3, "a"), (3, "a")] + cup + [(2.5, "a")] + [(1, "a")] * 1010
    try:
        for wait, k in steps:
            time.sleep(wait)
            if k: key(k, 1)
            time.sleep(.15)
            if k: key(k, 0)
        if t[2:]: time.sleep(4); key("a", 1)
    except BrokenPipeError: pass
    game.wait()
    if not TRAIN and os.path.exists(folder + "/recipes"): open("build/spirv/recipes", "ab").write(open(folder + "/recipes", "rb").read())
    last = [l for l in open(folder + "/log", errors="replace") if l.startswith("@")][-1:]
    return t, game.returncode, last[0].strip()[:60] if last else "nothing drawn"

os.makedirs(WORK, exist_ok=True)
save = open_save()
bad = 0
with concurrent.futures.ThreadPoolExecutor(JOBS) as pool:
    for t, code, last in pool.map(race, courses):
        bad += code != 0; print(t, "exit", code, last, flush=True)

def name_of(text):
    """The name render_vk.c gives a shader: hash() of its text in guest_gpu.h."""
    h, whole = 21, len(text) // 8 * 8
    for (v,) in struct.iter_unpack("<Q", text[:whole]): h = (h ^ v) * 0x9e3779b97f4a7c15 & 2**64 - 1; h ^= h >> 32
    for b in text[whole:]: h = (h ^ b) * 0x100000001b3 & 2**64 - 1
    return f"{h:016x}"

def fading(name):
    """What fades out is drawn with one more line, which drops what can't be seen. Which things do is up to the
    race, so each pixel shader gets that form too, and one met only that way its plain one."""
    text = open(f"build/spirv/{name}", "rb").read()
    out = re.search(rb"^((?:if\(\((vec4\(.*\))\)\.w<=K\.alpha\)discard;\n)?)o0=(vec4\(.*\));$", text, re.M)
    if not out or b"K.alpha" in text and not out[1] or b"float alpha;}K;" not in text: return False
    text = text[:out.start()] + (b"" if out[1] else b"if((" + out[3] + b").w<=K.alpha)discard;\n") + text[out.end(1):]
    to = "build/spirv/" + name_of(text)
    if os.path.exists(to + ".spv"): return False
    open(to + ".frag", "wb").write(text)
    subprocess.run(["glslangValidator", "-V", "--quiet", "-o", to + ".part", to + ".frag"], check=True)
    os.rename(to + ".part", to + ".spv")
    return True

if not TRAIN:
    met = [n for n in os.listdir("build/spirv") if n.endswith(".frag")]
    for n in met[:50]: assert name_of(open("build/spirv/" + n, "rb").read()) == n[:-5], n
    with concurrent.futures.ThreadPoolExecutor(6) as pool: print(sum(pool.map(fading, met)), "more for what fades")
print(sum(n.endswith(".spv") for n in os.listdir("build/spirv")), "shaders in build/spirv")
sys.exit(bad != 0)
