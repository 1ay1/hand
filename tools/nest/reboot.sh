#!/bin/sh
# A reboot, in a real window: hand and its keeper are killed at once, and the
# next hand -- no keeper running, the tab only on disk -- opens with the tab it
# had, not with a fresh one beside it. In its own headless sway (session.sh),
# with its own keeper and disk folder.
#   tools/nest/reboot.sh [hand binary] [shot.ppm]     exit 0: it came back
#   BEFORE=other/hand: the binary that ran before the reboot (an older release)
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
before=${BEFORE:-$bin}
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfg"; mkdir -m 700 "$T/disk"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
# every shell says it started, and the first one writes on its screen
echo "[ -s '$T/pids' ] || echo written-before-the-reboot; echo \$\$ >> '$T/pids'" > "$T/rc"
export HAND_KEEP_DISK="$T/disk" XDG_CONFIG_HOME="$T/cfg" SHELL=/bin/sh ENV="$T/rc" PS1='$ '
keeper() { "$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p'; }
tabs() { "$bin" keep --status 2>/dev/null | grep -cE ' (shown|free|restored) '; }

setsid "$before" </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while ! ls "$T"/disk/*.tab >/dev/null 2>&1 && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
nap 3   # its screen goes to disk once the output rests
k=$(keeper)
if [ -z "$k" ] || ! tr '\0' '\n' < "/proc/$k/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR"; then echo "  FAIL  no keeper of this session's own"; exit 1; fi
kill -9 "$win" "$k" $(cat "$T/pids") 2>/dev/null
nap 0.5

setsid "$bin" </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while [ "$(tabs)" -lt 1 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
nap 1.5
if [ "$(tabs)" = 1 ] && "$bin" keep --status 2>/dev/null | grep -qE '^ *1 .* shown '; then echo "  ok    the window opens with the tab it had"
else echo "  FAIL  the tab it had is not what the window shows:"; "$bin" keep --status; bad=1; fi
[ -n "$shot" ] && grim -t ppm "$shot"

k=$(keeper); kill "$win"
[ -n "$k" ] && tr '\0' '\n' < "/proc/$k/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$k"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
