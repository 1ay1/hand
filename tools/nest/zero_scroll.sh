#!/bin/sh
# zero inline under hand, in a REAL window -- but an isolated one: headless
# sway (session.sh), a virtual pointer (nestptr) and wtype, all on the nested
# display; zero on a private socket. Never touches your session.
#
#   tools/nest/zero_scroll.sh [path/to/hand] [path/to/zero]
#
# Checks, reading line numbers off the screen (barcode_lines.sh/readlines.py):
#   1. the wheel scrolls back, and new rows below don't move the view;
#   2. after zero would have taken the mouse back (5 s), the wheel still
#      scrolls on from there -- it doesn't jump to the live screen;
#   3. a wheel notch glides: frames land between whole rows.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
ZERO=${2:-$(command -v zero || echo zero)}
N=/tmp/hand-nest
B=$N/bin
fail=0
check() { if [ "$1" = 1 ]; then echo "ok    $2"; else echo "FAIL  $2"; fail=1; fi; }

"$HERE/session.sh" >/dev/null || exit 1
mkdir -p "$B"
if [ ! -x "$B/nestptr" ]; then
  wayland-scanner client-header "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.h" &&
  wayland-scanner private-code "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.c" &&
  sed 's|"wlr-virtual-pointer-unstable-v1-client-protocol.h"|"vp.h"|' "$HERE/nestptr.cpp" > "$B/nestptr.cpp" &&
  gcc -c -O1 "$B/vp.c" -o "$B/vp.o" $(pkg-config --cflags wayland-client) &&
  g++ -std=c++20 -O1 -I"$B" "$B/nestptr.cpp" "$B/vp.o" -o "$B/nestptr" $(pkg-config --cflags --libs wayland-client) || exit 1
fi

export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0 WAYLAND_DISPLAY=wayland-1
unset ZERO_WINDOW ZERO_TAB TMUX
export ZERO_SOCKET=$N/zero.sock ZERO_NO_TOUR=1 SHELL=/bin/sh PS1='$ ' ENV=
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
PTR=$!
i=0; until grep -q ready $N/ptr.log 2>/dev/null || [ $i -ge 30 ]; do sleep 0.1; i=$((i+1)); done
p() { echo "$*" >> $N/ptr.cmds; }
setsid "$HAND" </dev/null >$N/hand.log 2>&1 &
HPID=$!
stop() {
  kill $HPID $PTR 2>/dev/null
  for q in $(pgrep -x zero) $(pgrep -x nestptr) $(pgrep -x tail); do
    tr '\0' '\n' </proc/$q/environ 2>/dev/null | grep -q "ZERO_SOCKET=$N/\|XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done 2>/dev/null
  [ -f $N/sway.pid ] && kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
sleep 1.5
wtype -s 700 "$ZERO new t /bin/sh $HERE/barcode_lines.sh" -k Return
sleep 7                                         # history written, the live region running
top() { python3 -c "
import sys; exec(open('$HERE/readlines.py').read().replace('for p in sys.argv[1:]:', 'for p in []:'))
ls = read('$1'); print(ls[0][1] if len(ls) > 3 else -1)"; }
pos() { python3 -c "
import sys; exec(open('$HERE/readlines.py').read().replace('for p in sys.argv[1:]:', 'for p in []:'))
r = position('$1'); print(round(r[0]) if r else -1, round(r[1], 2) if r else 0)"; }

grim -t ppm $N/live.ppm
p move 800 300; p wheel -6
sleep 1; grim -t ppm $N/back.ppm
sleep 3; grim -t ppm $N/back3.ppm
L=$(top $N/live.ppm); A=$(top $N/back.ppm); A3=$(top $N/back3.ppm)
check "$([ "$A" -ge 0 ] && [ "$A" -lt "$L" ] && echo 1)" "the wheel scrolls back (top line $L -> $A)"
check "$([ "$A3" = "$A" ] && echo 1)" "...and rows added below keep the view (3 s later: $A3)"

sleep 3                                         # zero would take the mouse back by now
p wheel -2
sleep 1.2; grim -t ppm $N/again.ppm
G=$(top $N/again.ppm)
check "$([ "$G" -ge 0 ] && [ "$G" -lt "$A" ] && echo 1)" "a later wheel scrolls on from there, no jump to live ($A -> $G)"

rm -f $N/g*.ppm
p wheel -1
for k in 0 1 2 3 4 5 6 7 8 9; do grim -t ppm $N/g$k.ppm; done
sleep 0.6; grim -t ppm $N/gz.ppm
between=0; seen=""
set -- $(pos $N/gz.ppm); Z=$1; cell=${2%.*}; [ "$cell" -gt 0 ] || cell=16
for k in 0 1 2 3 4 5 6 7 8 9; do
  set -- $(pos $N/g$k.ppm); P=$1
  [ "$P" -ge 0 ] || continue
  seen="$seen $(( P - Z ))"
  m=$(( (P - Z) % cell ))
  [ $m -ne 0 ] && between=$((between + 1))
done
check "$([ $between -ge 2 ] && echo 1)" "a wheel notch glides: $between of 10 frames between whole rows (px from rest:$seen)"
exit $fail
