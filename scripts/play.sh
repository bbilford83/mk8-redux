#!/bin/sh
# play.sh: Mario Kart 8 on the handheld's own screen and buttons, as root. The same for all handhelds: small ones get
# lower settings and are watched for memory. The first start gets the player's game ready, see tools/first-start.c.
# FN (or the left stick's button and ZR) opens the menu; FN and Start (or L3 and Start) end the game.
# This is in engine/, which an update replaces. Beside it: the player's game in roms/, what is made of it in game/ and
# shaders/, saves/, and the log, mk8rlog.txt. What the menu saves goes before the values here.
# To try another value for once: engine/play.sh NAME=value ...
# MK8_DEVICE=small or MK8_DEVICE=large goes before what is found here. MK8_ROOT=<folder> stands in for / in tests.
cd "$(dirname "$0")/.." || exit 1
[ -f engine/first-start ] || { echo "play.sh: first-start is missing in $PWD/engine: copy the MK8 Redux folder again" | tee mk8rlog.txt; exit 1; }

# --- which kind of handheld ---

# Small: 1 GB, of which the kernel shows less, or the R36S's chip. 1500000 kB is well between 1 and 2 GB.
memory=$(awk '/^MemTotal/ { print $2 }' "$MK8_ROOT/proc/meminfo" 2>/dev/null)
chip=$(cat "$MK8_ROOT/proc/device-tree/compatible" 2>/dev/null | tr "\0" " ")
if [ -z "$MK8_DEVICE" ]; then
    MK8_DEVICE=large
    [ "${memory:-9999999}" -ge 1500000 ] || MK8_DEVICE=small
    case $chip in *rk3326*) MK8_DEVICE=small ;; esac
fi
# EmulationStation as a service (ArkOS) keeps 400 MB and the screen, so on a small one it is stopped meanwhile and
# started again when this ends. Elsewhere screen.sh sees to the screen.
menu=
if [ $MK8_DEVICE = small ] && command -v systemctl > /dev/null && systemctl cat emulationstation > /dev/null 2>&1; then menu=emulationstation; fi
# Started from EmulationStation's own menu this belongs to its service, and stopping that ends all of the service.
# So it goes on as a service of its own, which lives to start EmulationStation again.
if [ -n "$menu" ] && [ -z "$MK8_APART" ] && command -v systemd-run > /dev/null; then
    exec systemd-run --quiet --collect --setenv=MK8_APART=1 --setenv=MK8_DEVICE=$MK8_DEVICE /bin/sh "$PWD/engine/play.sh" "$@"
fi

# From here on everything that goes wrong is in the log, also before the game starts.
[ -f mk8rlog.txt ] && mv mk8rlog.txt mk8rlog.last.txt
{ echo "play: MK8 Redux $(cat engine/VERSION) in $PWD"; uname -a; grep -h PRETTY_NAME "$MK8_ROOT/etc/os-release"; } > mk8rlog.txt 2>&1
exec 2>> mk8rlog.txt

# --- its settings ---

if [ $MK8_DEVICE = small ]; then
    set -- LIGHTS_EVERY=8 SPOTS=0 TEX_MAX=256 BACKGROUND=0 SHADOWS=0 GLOW=0 KART_FAR=300 KART_EVERY=3 KART_LOD=0.25 STEPS_MOST=6 "$@"
else
    set -- PANVK_DRM_OVERLAP=1 PANVK_HEAPS=8 LIGHTS_EVERY=4 GLOW_EVERY=2 KART_FAR=1000 KART_LOD=0.08 "$@"
fi
mkdir -p roms game shaders/spirv saves
sh engine/update.sh check > /dev/null 2>&1 < /dev/null &   # the next start asks
(cd engine && chmod +x mk8 first-start mk8-redux makeshaders glslangValidator) 2> /dev/null   # a copy over USB leaves them without
# The program looks for these beside what they belong to.
put() { cmp -s "engine/$1" "$2/$1" || cp "engine/$1" "$2/"; }
put menu.font game; put font.ttf game; put spirv.recipes shaders
# shaders/spirv.pack: shaders made ahead, on the first start or on a PC. For one that isn't in it glslangValidator
# (looked for here first) makes it on the handheld: half a second, once, kept in shaders/spirv/.
# The driver's own cache is in shaders/ too.
play() {
    echo "play: $MK8_DEVICE, ${memory:-?} kB, ${chip:-?}"
    PATH="$PWD/engine:$PATH" MESA_SHADER_CACHE_DIR="$PWD/shaders" exec env MESA_DISK_CACHE_SINGLE_FILE=1 PANEL=1 \
        VULKAN=engine/vk/libvulkan_panfrost.so PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 PANVK_FREE_COUNTS=1 PANVK_ONE_VTC=6 SPIRV=shaders/spirv \
        FRAME_CAP=60 HIDE=4 DYNRES=auto OWN_WALKS=1 HELPS=1 SOLO=60 COPY_DRAWS=1 VERTEX_WAIT=2 LATE_SIGNAL=1 \
        "$@" sh engine/screen.sh sh engine/fast.sh engine/first-start engine/mk8 game/image.bin game/content saves
}
if [ $MK8_DEVICE = large ]; then (play "$@") >> mk8rlog.txt 2>&1; exit; fi

# --- a small one: watched ---

run='' ssh_was=''
back() {
    trap - EXIT
    [ -z "$run" ] || { { pkill -x 'mk8|first-start' || killall mk8 first-start; } 2>/dev/null; wait "$run"; }   # fast.sh then puts the clocks back
    echo "$ssh_was" | while read -r pid was; do [ -z "$pid" ] || echo "$was" > "/proc/$pid/oom_score_adj"; done 2>/dev/null
    [ -z "$menu" ] || systemctl start --job-mode=ignore-dependencies $menu   # or it plays the start-up video first
}
trap back EXIT; trap 'exit 1' INT TERM HUP
[ -z "$menu" ] || systemctl stop $menu
# Rereading programs' own code for want of memory can stop the device for minutes: end the game first, keep ssh.
for s in $(pidof sshd); do
    ssh_was="$ssh_was$s $(cat "/proc/$s/oom_score_adj")
"
    echo -1000 > "/proc/$s/oom_score_adj"
done 2>/dev/null
play "$@" >> mk8rlog.txt 2>&1 &
run=$!
sleep 1
# pidof only where there's no pgrep: on ArkOS it leaves out a program that waits on the hardware, just when memory is short.
# The first start's own programs are watched as the game is.
while kill -0 $run 2>/dev/null; do
    game=$(pgrep -x 'mk8|mk8-redux|makeshaders' 2>/dev/null || pidof mk8 mk8-redux makeshaders)
    # With what Mali's kernel driver keeps for the next time: Linux gets it when it's short, but doesn't count it.
    pool=$(cat "$MK8_ROOT"/sys/class/misc/mali0/device/mem_pool_size "$MK8_ROOT"/sys/kernel/debug/mali0/ctx/*_*/mem_pool_size 2>/dev/null | awk '{ n += $1 } END { print int(n * 4) }')
    left=$(awk -v p="${pool:-0}" '/^MemAvailable/ { a = $2 } /^CmaFree/ { c = $2 } END { print int((a - c + p) / 1024) }' "$MK8_ROOT/proc/meminfo")
    [ "$left" -ge 40 ] && low=0 || low=$((low + 1))
    [ "${low:-0}" -lt 5 ] || { echo "play: $left MB left for 5 s, stopped" >> mk8rlog.txt; [ -z "$game" ] || kill -9 $game; }
    for g in $game; do echo 1000 > "/proc/$g/oom_score_adj"; done 2>/dev/null; sleep 1
done
run=
