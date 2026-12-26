#!/bin/bash
# build.sh <game> [--out dir] [--wait]
#
# Sets MK8 Redux up on this PC with your own Mario Kart 8, a .wua file or a
# dumped folder with code and content in it, so the handheld doesn't have to on
# its first start. With no game it asks for it. Nothing is installed, compiled
# or played for it. --wait waits for Enter at the end.
# Leaves "MK8 Redux" and "MK8 Redux.sh" in the output directory, build/ by
# default, to copy into the ports folder on the card. The same for every handheld.
# Needs bin/, which the kit has: what a release has for the handheld, and in
# bin/pc the same programs for this PC. scripts/kit.sh makes it from the sources.
set -euo pipefail

unset CDPATH
repo="$(cd "$(dirname "$0")/.." && pwd)"
game="" out="$repo/build"
while [ $# -gt 0 ]; do
    case "$1" in
        --out) out="$(mkdir -p "$2" && cd "$2" && pwd -P)"; shift 2 ;;
        --wait) trap 'code=$?; read -rp "press Enter to close " _ || true; exit $code' EXIT; shift ;;
        -h|--help) sed -n '2,12s/^# \{0,1\}//p' "$0"; exit 0 ;;
        *) game="$(realpath "$1")"; shift ;;
    esac
done
if [ -z "$game" ] && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    if command -v kdialog >/dev/null; then game=$(kdialog --title "Pick your Mario Kart 8" --getopenfilename "$HOME" "*.wua|Wii U games" 2>/dev/null || true)
    elif command -v zenity >/dev/null; then game=$(zenity --file-selection --title="Pick your Mario Kart 8" --file-filter="Wii U games | *.wua" 2>/dev/null || true); fi
fi
[ -n "$game" ] || { echo "usage: scripts/build.sh <game> [--out dir]"; exit 2; }
[ -e "$game" ] || { echo "no such file: $game"; exit 2; }
bin="$repo/bin"
[ -f "$bin/MK8 Redux/engine/mk8" ] && [ -f "$bin/pc/first-start" ] || { echo "== failed There are no built programs in $bin. Take the kit from a release, or see MAINTAINING.md."; exit 1; }

echo "== putting MK8 Redux together"
to="$out/MK8 Redux"
mkdir -p "$to"; rm -rf "${to:?}/engine"
# over what was built before: the saves and the unpacked game stay
cp -r --remove-destination "$bin/MK8 Redux/." "$to/"
cp --remove-destination "$bin/MK8 Redux.sh" "$out/"
mkdir -p "$repo/build"
printf '%s\n' "$game" --out "$out" > "$repo/build/last"
# the handheld's own first start, without a screen
(cd "$to" && TOOLS="$bin/pc" "$bin/pc/first-start" -pc "$game")
echo "== done. Copy \"MK8 Redux\" and \"MK8 Redux.sh\" from $out into your ports folder."
