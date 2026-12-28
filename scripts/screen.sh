#!/bin/sh
# screen.sh <command...>: gives it the screen while it runs, where a desktop or EmulationStation has it, then puts
# everything back. Does nothing where there is neither, as on BananaOS. From Pocket Native's engine/run.
vt='' kwin='' dark='' offline='' es=''
back() {
    trap - EXIT
    for c in $offline; do echo 0 > "$c"; done 2>/dev/null
    if [ -n "$vt" ]; then
        chvt "$vt"
        # sway's libinput finds its devices again only once one changes
        udevadm trigger --action=change /sys/class/input/event0 2>/dev/null
        # a sway that came back with no panels is started again, outside the menu's unit, which goes with it
        sock=${SWAYSOCK:-$(ls "${XDG_RUNTIME_DIR:-/var/run/0-runtime-dir}"/sway-ipc.*.sock 2>/dev/null | head -n 1)}
        if [ -n "$sock" ] && command -v swaymsg > /dev/null; then
            i=0
            until swaymsg -s "$sock" -t get_outputs 2>/dev/null | grep -q '"active": true'; do
                i=$((i + 1))
                if [ $i -ge 60 ]; then
                    echo "screen: sway has no panels after the game, starting it again"
                    systemd-run --no-block --collect sh -c 'systemctl restart sway.service; systemctl is-active -q essway.service || systemctl start essway.service' > /dev/null 2>&1
                    break
                fi
                sleep 0.05
            done
        fi
    fi
    # the menu drew through the kwin that stopped, so it starts again after kwin
    if [ -n "$kwin" ]; then
        for b in $dark; do echo 4 > "$b"; done 2>/dev/null
        systemd-run --no-block --collect sh -c 'systemctl start kwin.service; systemctl restart essway.service' > /dev/null 2>&1
    fi
    [ -z "$es" ] || kill -CONT $es
}
trap back EXIT; trap 'exit 1' INT TERM HUP
es=$(pgrep -f '^/usr/bin/emulationstation/emulationstation( |$)' 2>/dev/null)
[ -z "$es" ] || kill -STOP $es
# ROCKNIX: sway has the panels. Switching the console away from it has seatd take them from it for the game.
if systemctl is-active -q sway.service 2>/dev/null && command -v chvt > /dev/null; then
    vt=$(fgconsole 2>/dev/null)
    case $vt in ''|12) vt=1 ;; esac
    printf '\033[2J\033[H\033[?25l' > /dev/tty12
    chvt 12
elif systemctl is-active -q kwin.service 2>/dev/null; then
    # ROCKNIX 20261208 on: kwin opens the panels itself, so a console switch takes nothing from it and it stops for
    # the game. Alone: the menu's unit needs it, and this script's unit goes with that one
    kwin=1
    systemctl stop --job-mode=ignore-requirements kwin.service
    printf '\033[2J\033[H' > /dev/tty0
    # a second panel kwin had nothing on has its light off
    for b in /sys/class/backlight/*/bl_power; do
        if [ -f "$b" ] && [ "$(cat "$b")" != 0 ]; then dark="$dark $b"; echo 0 > "$b"; fi
    done
fi 2>/dev/null
# a blanked console turns the panels off under the game
[ -z "$vt$kwin" ] || echo 0 2>/dev/null > /sys/class/graphics/fb0/blank
# spruceOS (Miyoo Flip) keeps two of the four cores off to save battery
for c in /sys/devices/system/cpu/cpu[1-9]/online; do
    if [ -f "$c" ] && [ "$(cat "$c")" = 0 ]; then offline="$offline $c"; echo 1 > "$c"; fi
done 2>/dev/null
"$@"
