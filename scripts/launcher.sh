#!/bin/bash
# starts the game from the ports list: beside its folder or in it
d="$(dirname "$0")"; [ -f "$d/engine/play.sh" ] || d="$d/MK8 Redux"
# ArkOS runs ports as a user, and a copy over USB leaves nothing executable
[ "$(id -u)" = 0 ] || exec sudo -n bash "$d/engine/play.sh"
exec bash "$d/engine/play.sh"
