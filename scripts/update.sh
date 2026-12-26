#!/bin/bash
# update.sh [--wait]: brings this kit up to the latest release of
# MK8 Redux, then sets the last game up again with it. The kit's old files go in .old. --check
# only says whether a new version is out, --wait waits for Enter at the end.
#
# the braces have bash read all of it before it runs, as it replaces itself
{
set -euo pipefail

unset CDPATH
repo="$(cd "$(dirname "$0")/.." && pwd)"
releases="${MK8_REDUX_RELEASES:-https://api.github.com/repos/whovian64/mk8-redux/releases/latest}"
check="" wait=""
while [ $# -gt 0 ]; do
    case "$1" in
        --check) check=1; shift ;;
        --wait) wait=1; shift ;;
        -h|--help) sed -n '2,5p' "$0"; exit 0 ;;
        *) echo "usage: scripts/update.sh [--check]"; exit 2 ;;
    esac
done

finish() {
    local code=$?
    [ -n "$wait" ] && { read -rp "press Enter to close " _ || true; }
    exit $code
}
trap finish EXIT

current=$(cat "$repo/bin/MK8 Redux/engine/VERSION" 2>/dev/null) || { [ -n "$check" ] || echo "there is no built kit here to update"; exit 1; }
if ! release=$(curl -fsSL -m 10 -H "User-Agent: mk8-redux" "$releases" 2>/dev/null); then
    [ -n "$check" ] && exit 0
    echo "could not reach GitHub to look for a new version"
    exit 1
fi
field() { printf %s "$release" | grep -o "\"$1\": *\"[^\"]*\"" | head -1 | sed 's/.*: *"\(.*\)"/\1/' || true; }   # nothing there: nothing said
latest=$(field tag_name) latest=${latest#v}
newer=""
[ -n "$latest" ] && [ "$latest" != "$current" ] && [ "$(printf '%s\n%s\n' "$current" "$latest" | sort -V | tail -1)" = "$latest" ] && newer=1

if [ -n "$check" ]; then
    [ -n "$newer" ] && echo "== MK8 Redux $latest is out, you have $current. scripts/update.sh updates this kit and sets your game up again."
    exit 0
fi
if [ -z "$newer" ]; then
    echo "this kit is up to date, MK8 Redux $current"
    exit 0
fi

url=$(printf %s "$release" | grep -o '"browser_download_url": *"[^"]*mk8-redux-kit-[^"]*-x86_64\.tar\.gz"' | head -1 | sed 's/.*: *"\(.*\)"/\1/' || true)
[ -n "$url" ] || { echo "== failed The release has no kit to update to. Download the new kit instead."; exit 1; }
echo "== downloading MK8 Redux $latest"
work="${repo:?}/.update/kit"
rm -rf "${work:?}" && mkdir -p "$work"
curl -fsSL -H "User-Agent: mk8-redux" "$url" | tar xz -C "$work"
[ -f "$work/scripts/build.sh" ] && [ -f "$work/bin/MK8 Redux/engine/mk8" ] || { echo "== failed The download is not a MK8 Redux kit."; exit 1; }
echo "== replacing this kit's files, the old ones go in .old"
rm -rf "${repo:?}/.old" && mkdir "$repo/.old"
# git has the rest of a clone
if [ -d "$repo/.git" ]; then git -C "$repo" pull --ff-only; new=("$work/bin"); else shopt -s dotglob; new=("$work"/*); fi
for item in "${new[@]}"; do
    name=$(basename "$item")
    [ -e "$repo/$name" ] && mv "$repo/$name" "$repo/.old/"
    mv "$item" "$repo/"
done
rm -rf "${repo:?}/.update"

# the last game again with the new kit
[ -f "$repo/build/last" ] || { echo "nothing was built here yet"; exit 0; }
exec bash "$repo/scripts/rebuild.sh"
}
