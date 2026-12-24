#!/bin/sh
# Tabs managed from the tabs page alone, in a real window: three tabs run on
# another machine, no window shows them. On the page (ctrl+shift+L):
#   its name, del, del      -> the first is ended there, unopened
#   its name, alt+enter     -> the second gets a window of its own
# The other machine here is a second keeper on this computer, reached as ssh
# reaches one (by its stdio). In its own headless sway (session.sh).
#   tools/nest/tabs_manage.sh [hand binary] [shot.ppm]     exit 0: both done
#   VIA="ssh -T host": the other machine is that host's hand (a keeper of its own there)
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
listed() { "$bin" keep --status 2>/dev/null | grep -c ' farbox: '; }
shown() { "$bin" keep --status 2>/dev/null | grep -c ' shown  farbox: '; }

if [ -n "$VIA" ]; then
  F=/tmp/hand-nest-far-$$
  far() { $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; $1"; }
  there="hand"
else
  F=$T/far
  far() { sh -c "$1"; }
  there="$bin"
fi
# the window first: one that starts later takes the free tabs of its keeper's places with it
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while [ "$(windows)" -lt 1 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
n=0; while ! "$bin" keep --status 2>/dev/null | grep -q ' shown ' && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done

far "mkdir -p $F/alpha $F/bravo $F/charlie $F/delta"
for n in alpha bravo charlie delta; do
  far "cd $F/$n && $there keep --address $F/keep.sock --open -- sh -c 'echo far-$n; while read -r w; do echo \$w >> $F/got-$n; done'" >/dev/null ||
    { echo "  FAIL  no tab could be started there ($n)"; bad=1; }
done
if [ -n "$VIA" ]; then
  # shellcheck disable=SC2086
  "$bin" keep --reach farbox -- $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; exec hand keep --stdio --address $F/keep.sock" >"$T/reach" 2>&1
else
  "$bin" keep --reach farbox -- "$bin" keep --stdio --address "$F/keep.sock" >"$T/reach" 2>&1
fi
grep -q 'up · 4 tabs' "$T/reach" || { echo "  FAIL  not linked with four tabs: $(cat "$T/reach")"; bad=1; }
if [ "$(shown)" = 0 ]; then echo "  ok    four tabs run on the other machine, linked and listed, none shown"
else echo "  FAIL  $(shown) of them are shown before anything was asked"; bad=1; fi

# one wtype for the lot (headless sway passes on only the first one's keys):
#   the page; "alpha", del, del; the filter cleared; "bravo", alt+enter
wtype -s 900 -M ctrl -M shift -k l -m shift -m ctrl -s 700 alpha -s 500 -k Delete -s 250 -k Delete \
      -s 900 -M ctrl -k u -m ctrl -s 300 bravo -s 500 -M alt -k Return -m alt

n=0; while [ "$(listed)" != 3 ] && [ $n -lt 80 ]; do n=$((n+1)); nap 0.1; done
left=$(far "$there keep --address $F/keep.sock --status" 2>/dev/null | sed -n 's/^tabs *//p')
if [ "$(listed)" = 3 ] && [ "$left" = 3 ] && ! far "$there keep --address $F/keep.sock --status" 2>/dev/null | grep -q '/alpha'; then
  echo "  ok    del, del on its row: the tab is ended on the other machine, never opened here"
else echo "  FAIL  $(listed) listed here, ${left:-no} there (alpha should be gone)"; bad=1; fi

n=0; while { [ "$(windows)" -lt 2 ] || [ "$(shown)" -lt 1 ]; } && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
if [ "$(windows)" = 2 ] && [ "$(shown)" = 1 ] && "$bin" keep --status 2>/dev/null | grep ' shown  farbox: ' | grep -q '/bravo'; then
  echo "  ok    alt+enter on its row: the tab has a window of its own (2 windows, bravo shown in the new one)"
else echo "  FAIL  $(windows) windows, $(shown) of its tabs shown"; "$bin" keep --status; bad=1; fi
nap 0.4
[ -n "$shot" ] && grim -t ppm "$shot"

kill "$win" 2>/dev/null
n=0; while [ "$(windows)" -gt 1 ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
for p in $(pgrep -u "$(id -u)" -x hand); do
  [ "$p" != "$keeper" ] && tr '\0' '\n' < "/proc/$p/environ" 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" &&
    ! tr '\0' ' ' < "/proc/$p/cmdline" | grep -q ' keep' && kill "$p" 2>/dev/null
done
[ -n "$keeper" ] && tr '\0' '\n' < "/proc/$keeper/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$keeper"
fk=$(far "$there keep --address $F/keep.sock --status" 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
[ -n "$fk" ] && [ "$fk" != "$keeper" ] && far "kill $fk"
[ -n "$VIA" ] && far "rm -rf $F"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
