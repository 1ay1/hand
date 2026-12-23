#!/bin/sh
# Scroll back through history while an agent animates below it, under zero
# inline -- in a real window (isolated: tools/nest). Smooth means every
# refresh of the glide gets its own frame: mayag counts the animation ticks
# that skipped one (MAYAG_PRESENTSTATS), and any is a FAIL.
#   tools/nest/scroll_anim.sh [hand] [zero]
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
ZERO=${2:-$(command -v zero || echo zero)}
N=/tmp/hand-nest
cd "$HOME"
"$HERE/session.sh" >/dev/null || exit 1
B=$N/bin; mkdir -p "$B"
wayland-scanner client-header "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.h" &&
wayland-scanner private-code "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.c" &&
sed 's|"wlr-virtual-pointer-unstable-v1-client-protocol.h"|"vp.h"|' "$HERE/nestptr.cpp" > "$B/nestptr.cpp" &&
gcc -c -O1 "$B/vp.c" -o "$B/vp.o" $(pkg-config --cflags wayland-client) &&
g++ -std=c++20 -O1 -I"$B" "$B/nestptr.cpp" "$B/vp.o" -o "$B/nestptr" $(pkg-config --cflags --libs wayland-client) || exit 1
export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0 WAYLAND_DISPLAY=wayland-1
unset ZERO_WINDOW ZERO_TAB TMUX
export ZERO_SOCKET=$N/zero.sock ZERO_NO_TOUR=1 SHELL=/bin/sh PS1='$ ' ENV= MAYAG_PRESENTSTATS=1
mkdir -p $N/config
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
PTR=$!
sleep 0.5
p() { echo "$*" >> $N/ptr.cmds; }
p move 800 300
setsid "$HAND" </dev/null >$N/hand.log 2>&1 &
H=$!
stop() {
  kill $H $PTR 2>/dev/null
  for q in $(pgrep -x zero) $(pgrep -x nestptr) $(pgrep -x tail) $(pgrep -x sh) $(pgrep -x python3); do
    tr '\0' '\n' </proc/$q/environ 2>/dev/null | grep -q "ZERO_SOCKET=$N/\|XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done 2>/dev/null
  kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
sleep 1.5
setsid wtype -s 700 "env XDG_CONFIG_HOME=$N/config $ZERO new t /bin/sh $HERE/agent_anim.sh" -k Return </dev/null >/dev/null 2>&1 &
sleep 8                                                # history written, the agent animating
before=$(grep -o 'judder [0-9]* of [0-9]*' $N/hand.log | tail -1)
for k in 1 2 3 4 5 6 7 8 9 10 11 12; do p wheel -2; sleep 0.4; p wheel 1; sleep 0.4; done
sleep 0.5
after=$(grep -o 'judder [0-9]* of [0-9]*' $N/hand.log | tail -1)
j0=$(echo "${before:-judder 0 of 0}" | awk '{print $2}'); t0=$(echo "${before:-judder 0 of 0}" | awk '{print $4}')
j1=$(echo "${after:-judder 0 of 0}" | awk '{print $2}'); t1=$(echo "${after:-judder 0 of 0}" | awk '{print $4}')
dj=$((j1 - j0)); dt=$((t1 - t0))
if [ $dt -ge 120 ] && [ $dj -eq 0 ]; then
  echo "ok    scrolling while an agent animates below: $dt glide frames, none skipped a refresh"; exit 0
fi
echo "FAIL  scrolling while an agent animates below: $dj of $dt glide frames skipped a refresh"; exit 1
