#!/bin/bash
# rebuild.sh [--wait]: builds the last game again, the way it was built then.
set -euo pipefail
cd "$(dirname "$0")/.."
[ -f build/last ] || { echo "nothing was built here yet"; exit 1; }
mapfile -t last < build/last
exec bash scripts/build.sh "${last[@]}" "$@"
