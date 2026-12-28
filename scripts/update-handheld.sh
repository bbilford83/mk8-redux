#!/bin/sh
# engine/update.sh check | fetch: a newer MK8 Redux from GitHub, on the handheld itself.
# check: puts the version that is out in .update/version when it's newer than this one, for the next start to ask about.
# fetch: gets it and checks it, to .update/new. tools/first-start.c asks and then puts it in engine's place.
{
cd "$(dirname "$0")/.." || exit 1
releases=${MK8_REDUX_RELEASES:-https://api.github.com/repos/whovian64/mk8-redux/releases/latest}
stop() { echo "$*"; exit 1; }
get() { if command -v curl > /dev/null; then curl -fsSL --connect-timeout 10 -H "User-Agent: mk8-redux" "$@"; else wget -q -T 10 -U mk8-redux "$1" -O "${3:--}"; fi; }   # <address> [-o <file>]
release=$(get "$releases" 2> /dev/null) || stop "Could not reach GitHub."
latest=$(echo "$release" | grep -o '"tag_name": *"v[0-9.]*"' | head -1 | grep -o '[0-9][0-9.]*')
newer=$(echo "$latest $(cat engine/VERSION)" | awk '{ split($1, a, "."); split($2, b, "."); for (i = 1; i < 5; i++) if (a[i] + 0 != b[i] + 0) { if (a[i] + 0 > b[i] + 0) print 1; exit } }')
if [ "$1" = check ]; then
    rm -rf .update/old .update/new .update/new.zip; [ -n "$newer" ] || { rm -f .update/version; exit; }
    mkdir -p .update; echo "$latest" > .update/version.part && mv .update/version.part .update/version; exit
fi
[ -n "$newer" ] || stop "This is the latest version."
name=mk8-redux-handheld-$latest-aarch64.zip
# each file's size comes before its address
set -- $(echo "$release" | grep -o '"size": *[0-9]*\|"browser_download_url": *"[^"]*"' | grep -B1 "/$name\"" | sed 's/^[^:]*: *//; s/"//g')
[ $# = 2 ] || stop "Version $latest has no download for handhelds."
rm -rf .update/new .update/new.zip; mkdir -p .update/new
get "$2" -o .update/new.zip & got=$!
while kill -0 $got 2> /dev/null; do echo "$(($(wc -c < .update/new.zip 2> /dev/null || echo 0) / 1000000)) $(($1 / 1000000))"; sleep 1; done
wait $got || stop "The download was interrupted."
get "${2%/*}/SHA256SUMS.txt" -o .update/sums || stop "The download was interrupted."
want=$(awk -v n="$name" '$2 == n || $2 == "*" n { print $1 }' .update/sums)
[ -n "$want" ] && [ "$(sha256sum < .update/new.zip | cut -c1-64)" = "$want" ] || stop "The download is damaged."
unzip -q .update/new.zip -d .update/new 2> /dev/null || python3 -m zipfile -e .update/new.zip .update/new || stop "The download could not be unpacked."
rm .update/new.zip
(cd ".update/new/MK8 Redux/engine" && chmod +x mk8 first-start mk8-redux makeshaders glslangValidator && sha256sum -c engine.sha256 > /dev/null 2>&1) || stop "The download is damaged."
sync; exit 0
}
