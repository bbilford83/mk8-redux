#!/bin/sh
# fast.sh <command...>: full clocks while it runs, then the old settings again. Needs root for the clocks.
g=$(ls -d /sys/class/devfreq/*gpu* 2>/dev/null | head -1); p=/sys/devices/system/cpu/cpufreq/policy0
og=$(cat "$g/governor" 2>/dev/null); op=$(cat $p/scaling_governor 2>/dev/null)
back() { [ -z "$og" ] || echo "$og" > "$g/governor"; [ -z "$op" ] || echo "$op" > $p/scaling_governor; }
trap back EXIT; trap 'exit 1' INT TERM HUP
[ -z "$og" ] || echo performance > "$g/governor"; [ -z "$op" ] || echo performance > $p/scaling_governor
"$@"
