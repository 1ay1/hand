#!/bin/sh
# A window for another machine's tabs: `hand --tabs-of X` (the tabs page's "all in
# a new window", ctrl+enter) opens with every tab that runs on X and none of its
# own, and each is a tab like any other: typed keys reach its program. X here is
# a second keeper on this computer, reached as ssh reaches one (by its stdio), and
# its three tabs were started with no window at all (`hand keep --open`).
# In its own headless sway (session.sh).
#   tools/nest/tabs_of.sh [hand binary] [shot.ppm]     exit 0: all there, typed into
#   VIA="ssh -T host": X is that host's hand instead (a keeper of its own there)
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfg"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
windows() { swaymsg -t get_tree | grep -c '"app_id": "'; }
shown() { "$bin" keep --status 2>/dev/null | grep -c ' shown  farbox: '; }

# the other machine: its keeper, three tabs no window shows, each in its folder
if [ -n "$VIA" ]; then
  F=/tmp/hand-nest-far-$$
  far() { $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; $1"; }
  there="hand"
else
  F=$T/far
  far() { sh -c "$1"; }
  there="$bin"
fi
far "mkdir -p $F/one $F/two $F/three"
for n in one two three; do
  far "cd $F/$n && $there keep --address $F/keep.sock --open -- sh -c 'echo far-$n; while read -r w; do echo \$w >> $F/got; done'" >/dev/null ||
    { echo "  FAIL  no tab could be started there ($n)"; bad=1; }
done

# this computer's keeper reaches it (the tabs page's link does this)
if [ -n "$VIA" ]; then
  # shellcheck disable=SC2086
  "$bin" keep --reach farbox -- $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; exec hand keep --stdio --address $F/keep.sock" >"$T/reach" 2>&1
else
  "$bin" keep --reach farbox -- "$bin" keep --stdio --address "$F/keep.sock" >"$T/reach" 2>&1
fi
if grep -q 'up · 3 tabs' "$T/reach"; then echo "  ok    the machine is linked: its three tabs are listed, none shown"
else echo "  FAIL  not linked with three tabs: $(cat "$T/reach")"; bad=1; fi

t0=$(date +%s%N)
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" --tabs-of farbox </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while [ "$(shown)" -lt 3 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
ms=$(( ($(date +%s%N) - t0) / 1000000 ))
if [ "$(shown)" = 3 ] && [ "$(windows)" = 1 ]; then echo "  ok    hand --tabs-of: one window, all three of its tabs in it (${ms} ms from start)"
else echo "  FAIL  $(shown) of its tabs shown in $(windows) windows"; "$bin" keep --status; bad=1; fi
local_tabs=$("$bin" keep --status 2>/dev/null | grep -c -E '^ +[0-9]+ .* (shown|free) +/' )
if [ "$local_tabs" = 0 ]; then echo "  ok    ...and no tab of its own (the one it started with made way)"
else echo "  FAIL  the window kept $local_tabs tab(s) of this computer beside them"; bad=1; fi

# a word for the tab in front: it reaches that tab's program on the other machine
wtype -s 600 carried -k Return
n=0; while ! far "grep -qx carried $F/got" 2>/dev/null && [ $n -lt 60 ]; do n=$((n+1)); nap 0.1; done
if far "grep -qx carried $F/got" 2>/dev/null; then echo "  ok    typed keys reach its program there"
else echo "  FAIL  the program there never got the word typed in the window"; bad=1; fi
nap 0.4
[ -n "$shot" ] && grim -t ppm "$shot"

kill "$win" 2>/dev/null
n=0; while [ "$(shown)" != 0 ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
left=$(far "$there keep --address $F/keep.sock --status" 2>/dev/null | sed -n 's/^tabs *//p')
if [ "$left" = 3 ]; then echo "  ok    the window gone, its tabs run on there"
else echo "  FAIL  ${left:-no} tabs left there after the window went, not 3"; bad=1; fi

# only keepers of this run: this session's own, and the far one made above
keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
[ -n "$keeper" ] && tr '\0' '\n' < "/proc/$keeper/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$keeper"
fk=$(far "$there keep --address $F/keep.sock --status" 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
[ -n "$fk" ] && [ "$fk" != "$keeper" ] && far "kill $fk"
[ -n "$VIA" ] && far "rm -rf $F"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
