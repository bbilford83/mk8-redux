#!/usr/bin/env python3
# tests/first-start.py [folder [update | first | second]]: tools/first-start.c on this PC, with stand-ins for mk8-redux, makeshaders and the game,
# made-up batteries and buttons from a pipe. The screens it shows stay in the folder as .ppm (build/first-start-tests).
import os, shutil, struct, subprocess, sys, time
top = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
to = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(top, "build/first-start-tests"))
shutil.rmtree(to, ignore_errors=True); os.makedirs(to)
program = os.path.join(to, "first-start")
subprocess.check_call(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-std=gnu11", "-Wall", "-Wextra", "-Wno-type-limits", "-I" + top + "/runtime", "-o", program, top + "/tools/first-start.c", "-lm", "-pthread"])
# Goes by the game's name; what it's asked is noted in calls.
REDUX = r'''#!/bin/sh
echo "redux $*" >> calls
case $1 in
list) case $2 in *Zelda*) echo "  1 0005_v0/code/Zelda.rpx" ;; *cut*) echo "damaged or incomplete archive" >&2; exit 1 ;; *) echo "  1 0005_v0/code/Turbo.rpx" ;; esac; exit ;;
setup) ;;
*) exit 9 ;;
esac
case $2 in
*EUR*) echo "$2: this isn't the version of Mario Kart 8 that this was made for (another region, or an update put in?)" >&2; exit 1 ;;
*full*) echo "2 files to unpack, 5000 MB; 1000 MB free"; echo "not enough room: 4001 MB more are needed" >&2; exit 1 ;;
*tight*) echo "2 files to unpack, 1000 MB; 1100 MB free"; sleep 20; exit ;;
*bad*) echo "writing the code"; echo "checking the archive"; echo "the archive is damaged: copy it again" >&2; exit 1 ;;
*killed*) kill -9 $$ ;;
*other*) if [ -e game/archive ]; then echo "game has another game's files in it, or not from here: take an empty folder" >&2; exit 1; fi ;;
esac
echo "9 files to unpack, 900 MB; 90000 MB free"; echo "writing the code"; cat "$2" > /dev/null 2>&1; sleep 0.4; echo code > game/written.bin; echo "checking the archive"; echo x > game/archive
mkdir -p game/content
for i in 1 2 3 4 5 6 7 8 9; do [ -e game/content/$i ] || { sleep ${SLOW:-0.05}; echo $i > game/content/$i; echo "written $i" >> calls; }; echo "${i}00 of 900 MB"; done
echo image > game/image.bin; echo "all there"
'''
SHADERS = r'''#!/bin/sh
echo "shaders $*" >> calls
[ "$1 $2 $3 $4 $5 $6" = "-progress -progress engine/spirv.list game/image.bin game/content shaders/spirv.pack" ] || exit 2
if [ -e noshaders ]; then echo "spirv.pack.part: No space left on device" >&2; exit 1; fi
for i in 1 2 3 4 5; do echo "$((i * 100)) 500"; sleep ${SLOW:-0.05}; done
echo pack > shaders/spirv.pack; echo "500 of 500 shaders, 1 MB, in 1.0 s, 0.1 of them for the game's files"
[ ! -e fewshaders ] || { echo "without 1 files, 2 of 9 shaders of the game, 3 programs; 0 don't compile"; exit 1; }
'''
failed = 0; part = sys.argv[2] if len(sys.argv) > 2 else ""
class Case:
    def __init__(self, name, games=(), battery=None):
        self.at = os.path.join(to, name.replace(" ", "-")); self.name = name; self.n = 0
        self.folder = os.path.join(self.at, "roms/ports/MK8 Redux")
        os.makedirs(self.folder + "/engine"); os.makedirs(self.folder + "/roms"); os.makedirs(self.at + "/power/battery"); os.makedirs(self.at + "/roms/wiiu")
        for f, text in (("mk8-redux", REDUX), ("makeshaders", SHADERS), ("mk8", '#!/bin/sh\necho "game $*" >> calls\n')):
            open(f"{self.folder}/engine/{f}", "w").write(text); os.chmod(f"{self.folder}/engine/{f}", 0o755)
        open(self.folder + "/engine/spirv.list", "w").write("list")
        shutil.copy(top + "/assets/fonts/menu.font", self.folder + "/engine/")
        self.sums()
        for g in games: self.game(g)
        self.battery(*(battery or (90, "Discharging")))
    def path(self, g): return os.path.join(self.folder, g)
    def game(self, g):
        p = self.path(g); os.makedirs(os.path.dirname(p), exist_ok=True); open(p, "w").write("the player's")
    def sums(self): subprocess.check_call("sha256sum mk8 mk8-redux makeshaders spirv.list menu.font > engine.sha256", shell=True, cwd=self.folder + "/engine")
    def battery(self, left, status):
        for f, v in (("type", "Battery"), ("capacity", left), ("status", status)): open(f"{self.at}/power/battery/{f}", "w").write(f"{v}\n")
    # keys: (seconds, code) from the start; signal: ends it after so long
    def run(self, keys=(), env={}, kill=None, seconds=30):
        self.n += 1; pictures = f"{self.at}/screens{self.n}"; os.makedirs(pictures)
        pipe = self.at + "/pad"
        if not os.path.exists(pipe): os.mkfifo(pipe)
        keep = os.open(pipe, os.O_RDWR)
        try: os.remove(self.folder + "/calls")
        except FileNotFoundError: pass
        p = subprocess.Popen([program, "engine/mk8", "game/image.bin", "game/content", "saves"], cwd=self.folder, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL,
            env={k: v for k, v in {**os.environ, "PICTURES": pictures, "PAD": pipe, "POWER": self.at + "/power", **env}.items() if v is not None})
        begin = time.time()
        for at, code in keys:
            if callable(code): time.sleep(max(0, begin + at - time.time())); code(); continue
            time.sleep(max(0, begin + at - time.time()))
            for down in (1, 0): os.write(keep, struct.pack("llHHi", 0, 0, 1, code, down))
        if kill: time.sleep(max(0, begin + kill - time.time())); p.kill()
        try: self.log = p.communicate(timeout=seconds)[1].decode()
        except subprocess.TimeoutExpired: p.kill(); self.log = p.communicate()[1].decode() + "\nHUNG"
        self.code = p.returncode; os.close(keep)
        self.calls = open(self.folder + "/calls").read() if os.path.exists(self.folder + "/calls") else ""
        self.screens = len(os.listdir(pictures))
        return self
    def check(self, what, good):
        global failed
        print("ok  " if good else "BAD ", self.name + ":", what)
        if not good: failed += 1; print(f"   ended with {self.code}\n   calls: {self.calls}\n   log: {self.log}")
A, B, X, START, FN = 305, 304, 307, 315, 708
if part in ("", "update"):
    # A newer version: found by engine/update.sh, asked for on the next start, fetched, checked and put in engine's place.
    import hashlib, json, zipfile
    def release(c, version="9.1.0", spoil=None):
        out = c.at + "/release"; new = out + "/MK8 Redux/engine"; shutil.rmtree(out, ignore_errors=True); os.makedirs(new)
        for f in ("mk8", "first-start", "mk8-redux", "makeshaders", "glslangValidator", "VERSION"): open(f"{new}/{f}", "w").write(version + "\n")
        shutil.copy(top + "/scripts/update-handheld.sh", new + "/update.sh")
        subprocess.check_call("sha256sum * > ../sums && mv ../sums engine.sha256", shell=True, cwd=new); open(out + "/MK8 Redux.sh", "w").write("new launcher")
        if spoil == "inside": open(new + "/mk8", "w").write("cut")
        name = f"mk8-redux-handheld-{version}-aarch64.zip"
        with zipfile.ZipFile(f"{out}/{name}", "w") as z:
            for d, _, fs in os.walk(out):
                for f in fs:
                    if f != name: z.write(os.path.join(d, f), os.path.relpath(os.path.join(d, f), out))
        sum = "0" * 64 if spoil == "sum" else hashlib.sha256(open(f"{out}/{name}", "rb").read()).hexdigest()
        open(out + "/SHA256SUMS.txt", "w").write(f"{'1' * 64}  other.zip\n{sum}  {name}\n")
        assets = [dict(name=n, size=os.path.getsize(f"{out}/{name}") if n == name else 5, browser_download_url=f"file://{out}/{n}") for n in ("a-kit.tar.gz", name, "SHA256SUMS.txt")]
        if spoil == "none": del assets[1]
        open(out + "/latest", "w").write(json.dumps(dict(tag_name="v" + version, assets=assets))); return {"MK8_REDUX_RELEASES": f"file://{out}/latest"}
    def installed(name, mine="1.10.0"):
        c = Case(name, ["roms/Mario Kart 8.wua"]); shutil.copy(top + "/scripts/update-handheld.sh", c.path("engine/update.sh")); open(c.path("engine/VERSION"), "w").write(mine + "\n")
        open(c.path("../MK8 Redux.sh"), "w").write("old launcher"); os.makedirs(c.path("saves")); open(c.path("saves/userdata.dat"), "w").write("save"); c.run(); return c
    def check(c, env): subprocess.run(["sh", c.path("engine/update.sh"), "check"], env={**os.environ, **env}, cwd="/"); return open(c.path(".update/version")).read().strip() if os.path.exists(c.path(".update/version")) else None
    def version(c): return open(c.path("engine/VERSION")).read().strip()
    c = installed("update"); e = release(c); c.check("newer found", check(c, e) == "9.1.0")
    c.run([(1, A), (5, A)], e)
    c.check("installed, save and game kept, says to open it again", version(c) == "9.1.0" and "Update installed" in c.log and open(c.path("saves/userdata.dat")).read() == "save" and os.path.exists(c.path("game/written.bin")) and "game game" not in c.calls)
    c.check("launcher too, nothing newer after it", open(c.path("../MK8 Redux.sh")).read() == "new launcher" and check(c, e) is None and not os.path.exists(c.path(".update/old")))
    c = installed("update not now"); e = release(c); check(c, e); c.run([(1, B)], e); first = version(c) == "1.10.0" and "game game" in c.calls
    c.run([(1, X)], e); second = "available" in c.log and "game game" in c.calls; check(c, e); c.run((), e); c.check("B plays, X never asks again", first and second and "available" not in c.log and "game game" in c.calls)
    for how, says in (("sum", "The download is damaged"), ("inside", "The download is damaged"), ("none", "no download for handhelds")):
        c = installed("update spoilt " + how); e = release(c, spoil=how); check(c, e); c.run([(1, A), (5, B)], e); c.check(f"says '{says}', the old one still plays", says in c.log and version(c) == "1.10.0" and "game game" in c.calls)
    c = installed("update offline"); check(c, release(c)); c.run([(1, A), (4, B)], {"MK8_REDUX_RELEASES": "file:///nowhere"}); c.check("says so, still plays", "Could not reach GitHub" in c.log and version(c) == "1.10.0" and "game game" in c.calls)
    c = installed("update same or older"); c.check("not asked", check(c, release(c, "1.10.0")) is None and check(c, release(c, "1.9.9")) is None)
if part == "update": print(f"{failed} failed" if failed else "all good"); sys.exit(failed > 0)
if part != "second":
    c = Case("archive", ["Mario Kart 8.wua"]).run()
    c.check("unpacked, shaders made, game started", c.code == 0 and "redux setup" in c.calls and "\nshaders " in c.calls and c.calls.endswith("game game/image.bin game/content saves\n"))
    c.check("the player's file is as it was", open(c.path("Mario Kart 8.wua")).read() == "the player's")
    c.run(); c.check("the next start goes straight to the game, with no screen", c.calls == "game game/image.bin game/content saves\n" and c.screens == 0)
    os.remove(c.path("Mario Kart 8.wua")); c.run(); c.check("and without the player's file", c.calls.startswith("game"))
    open(c.path("engine/spirv.list"), "a").write("more"); c.sums(); c.run(); c.check("another list: only the shaders again", "redux" not in c.calls and "shaders" in c.calls and "game game" in c.calls)
    open(c.path("engine/mk8-redux"), "a").write("# newer\n"); c.sums(); c.run([(2, B)]); c.check("another mk8-redux without the game: says so", "Update requires the game file" in c.log and "game game" not in c.calls)
    c.game("Mario Kart 8.wua"); c.run(); c.check("with it: made again", "redux setup" in c.calls and "game game" in c.calls and "written" not in c.calls)

    c = Case("wiiu folder", ["../../wiiu/Mario Kart 8.wua", "../../wiiu/Zelda.wua"]).run(); c.check("found beside ports, not the other game", "Kart 8.wua game" in c.calls and "setup" in c.calls and "Zelda.wua game" not in c.calls)
    c = Case("ports folder", ["../mk8.WUA"]).run(); c.check("found in ports", "mk8.WUA game" in c.calls)
    c = Case("roms folder", ["roms/Mario Kart 8.wua"]).run(); c.check("found", "roms/Mario Kart 8.wua game" in c.calls and "game game" in c.calls)
    c = Case("dumped in roms", ["roms/Mario Kart 8/0005_v0/code/Turbo.rpx"]).run(); c.check("found", "0005_v0 game" in c.calls and "game game" in c.calls)
    c = Case("dumped folder", ["code/Turbo.rpx", "content/data/x"]).run(); c.check("put right into MK8 Redux", "MK8 Redux game" in c.calls and "game game" in c.calls)
    c = Case("folder in a folder", ["Mario Kart 8/0005_v0/code/Turbo.rpx"]).run(); c.check("found", "0005_v0 game" in c.calls and "game game" in c.calls)
if part != "first":
    c = Case("two versions", ["A EUR.wua", "B.wua", "../../wiiu/C EUR.wua"]).run(); c.check("takes the right one", "game game" in c.calls)

    def fault(name, games, words, keys=((2.5, B),), **more):
        c = Case(name, games, more.pop("battery", None)); more.pop("before", lambda c: None)(c); c.run(keys, **more)
        c.check(f"says {words!r} and ends", words in c.log and c.code in (0, 1) and "game game" not in c.calls and c.screens > 0); return c
    fault("missing", [], "Game not found")
    fault("other game", ["Zelda.wua"], "Game not found")
    fault("wrong version", ["Mario Kart 8 (EUR).wua"], "Requires the US version")
    fault("no room", ["full.wua"], "4001 MB more required")
    fault("no room for shaders", ["tight.wua"], "800 MB more required")
    fault("damaged", ["bad.wua"], "Game file is damaged")
    fault("cut short", ["cut.wua"], "Game file is damaged")
    fault("killed", ["killed.wua"], "Not enough memory")
    fault("battery low", ["a.wua"], "Battery too low", battery=(12, "Discharging"))
    fault("damaged package", ["a.wua"], "MK8 Redux is damaged", before=lambda c: open(c.path("engine/mk8"), "a").write("x"))
    c = Case("charging", ["a.wua"], (3, "Charging")).run(); c.check("goes on with a charger", "game game" in c.calls)
    c = Case("battery empties", ["a.wua"]); c.run([(1, lambda: c.battery(5, "Discharging")), (3.5, B)], {"SLOW": "1"}); c.check("stops", "Battery too low" in c.log and "game game" not in c.calls)
    c = Case("copied later"); c.run([(1.5, lambda: c.game("a.wua")), (2, A)]); c.check("found after A", "game game" in c.calls)
    c = Case("another copy", ["other.wua"]); os.makedirs(c.path("game/content")); open(c.path("game/archive"), "w").write("y"); c.run([(2, A)]); c.check("asks, deletes the old, goes on", "Different game file" in c.log and "game game" in c.calls)
    c = Case("another copy kept", ["other.wua"]); os.makedirs(c.path("game/content")); open(c.path("game/archive"), "w").write("y"); c.run([(2, B)]); c.check("B deletes nothing", os.path.exists(c.path("game/archive")))
    c = Case("few shaders", ["a.wua"]); open(c.path("fewshaders"), "w"); c.run(); c.check("plays without them", "game game" in c.calls)
    c = Case("no shaders", ["a.wua"]); open(c.path("noshaders"), "w"); c.run([(2.5, X)]); c.check("X plays all the same", "SD card full" in c.log and "game game" in c.calls)

    def left(): return subprocess.run(["pgrep", "-f", to + "|SLOWMARK"], capture_output=True, text=True).stdout
    for how, more in (("B", dict(keys=[(2.5, B)])), ("FN and Start", dict(keys=[(2.4, lambda: None)])), ("kill", dict(kill=2.5))):
        c = Case("stop with " + how, ["a.wua"])
        if how == "FN and Start":
            def both(): f = os.open(c.at + "/pad", os.O_WRONLY); [os.write(f, struct.pack("llHHi", 0, 0, 1, k, 1)) for k in (FN, START)]; os.close(f)
            more["keys"] = [(2.5, both)]
        c.run(env={"SLOW": "0.5"}, **more)
        first = c.calls.count("written"); time.sleep(1.2); still = open(c.path("calls")).read().count("written")
        c.check(f"stopped after {first} of 9, nothing goes on", 0 < first < 9 and still == first and "game game" not in c.calls)
        c.run(); c.check("goes on with the rest, then the game", c.calls.count("written") == 9 - first and "game game" in c.calls)
    # Handhelds without KMS: the real way to the screen, through /dev/fb0 (a stand-in), one with red first, one turned.
    plain, fake = to + "/first-start-fb", to + "/fake-fb.so"
    subprocess.check_call(["gcc", "-O1", "-std=gnu11", "-I" + top + "/runtime", "-o", plain, top + "/tools/first-start.c", "-lm", "-pthread"])
    subprocess.check_call(["gcc", "-O1", "-shared", "-fPIC", top + "/tests/handheld/fb.c", "-o", fake])
    usual = program
    for size, more in (("720x480", {}), ("720x720", {"FB_RED": "0"}), ("480x640", {}), ("640x480", {"FB_STUCK": "1"})):
        c = Case("fb0 " + size); program = plain; shot = c.at + "/shown.ppm"
        c.run([(2.5, B)], {"FB": size, "FB_SHOT": shot, "LD_PRELOAD": fake, "PICTURES": None, **more}, seconds=10); program = usual
        p = open(shot, "rb").read() if os.path.exists(shot) else b""
        c.check("shown, nothing see-through", p.startswith(b"P6 " + size.replace("x", " ").encode()) and len(set(p[20:])) > 8 and "HUNG" not in c.log and " 0 pixels see-through" in c.log)
print(f"{failed} failed" if failed else "all good"); sys.exit(failed > 0)
