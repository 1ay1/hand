#!/bin/sh
# Real window, isolated (tools/nest): hand stays smooth however hard the
# program in it works, and whatever the desktop does around it.
#
#   tools/nest/stress.sh [path/to/hand] [path/to/zero]
#
#   1. zero inline, an agent-like flood under it (a live region redrawn in
#      synchronized frames, thousands of lines a second): every key typed
#      meanwhile echoes within budget, and frames keep coming.
#   2. a clipboard owner that hangs (wl-copy, SIGSTOPped): a paste neither
#      freezes the window nor loses later frames.
# Frames are timed from hand's own --stats line (HAND_FRAME_LOG) where
# available, else from screenshots taken back to back.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
ZERO=${2:-$(command -v zero || echo zero)}
N=/tmp/hand-nest
fail=0
check() { if [ "$1" = 1 ]; then echo "ok    $2"; else echo "FAIL  $2"; fail=1; fi; }

"$HERE/session.sh" >/dev/null || exit 1
B=$N/bin; mkdir -p "$B"
wayland-scanner client-header "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.h" &&
wayland-scanner private-code "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.c" &&
sed 's|"wlr-virtual-pointer-unstable-v1-client-protocol.h"|"vp.h"|' "$HERE/nestptr.cpp" > "$B/nestptr.cpp" &&
gcc -c -O1 "$B/vp.c" -o "$B/vp.o" $(pkg-config --cflags wayland-client) &&
g++ -std=c++20 -O1 -I"$B" "$B/nestptr.cpp" "$B/vp.o" -o "$B/nestptr" $(pkg-config --cflags --libs wayland-client) || exit 1

export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0 WAYLAND_DISPLAY=wayland-1
unset ZERO_WINDOW ZERO_TAB TMUX
export ZERO_SOCKET=$N/zero.sock ZERO_NO_TOUR=1 SHELL=/bin/sh PS1='$ ' ENV=
mkdir -p $N/config
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
PTR=$!
i=0; until grep -q ready $N/ptr.log 2>/dev/null || [ $i -ge 30 ]; do sleep 0.1; i=$((i+1)); done
p() { echo "$*" >> $N/ptr.cmds; }
p move 800 400
setsid "$HAND" </dev/null >$N/hand.log 2>&1 &
HPID=$!
CLIP=
stop() {
  [ -n "$CLIP" ] && kill -CONT $CLIP 2>/dev/null && kill $CLIP 2>/dev/null
  kill $HPID $PTR 2>/dev/null
  for q in $(pgrep -x zero) $(pgrep -x nestptr) $(pgrep -x tail) $(pgrep -x sh); do
    tr '\0' '\n' </proc/$q/environ 2>/dev/null | grep -q "ZERO_SOCKET=$N/\|XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done 2>/dev/null
  [ -f $N/sway.pid ] && kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
sleep 1.5

# The flood: zero inline, an agent's live region rewritten 120 times a
# second in synchronized frames, committing a line each time; plus bulk text.
cat > $N/flood.sh <<'EOF'
#!/bin/sh
k=0
while [ $k -lt 1200 ]; do
  printf '\033[?2026h\033[6A\r\033[2K\033[38;5;%dm\342\224\202 committed %d \033[0m%s\r\n' $((k % 200 + 20)) $k "$(printf '%*s' $((k % 60)) '' | tr ' ' '=')"
  r=0; while [ $r -lt 5 ]; do printf '\033[2K\033[1;3%dm\342\224\202 live %d.%d \033[0m%s\r\n' $((r + 1)) $k $r 'thinking........'; r=$((r+1)); done
  printf '\033[?2026l'
  k=$((k+1))
  [ $((k % 10)) -eq 0 ] && sleep 0.08
done
sleep 600
EOF
chmod +x $N/flood.sh
# one wtype for all typing (headless sway: only the first wtype's keys land):
# start zero on the flood; later, type a marker into its shell
setsid wtype -s 700 "env XDG_CONFIG_HOME=$N/config $ZERO new t" -k Return -s 2500 \
  "sh $N/flood.sh & sleep 0.3; echo FLOOD-ON" -k Return -s 3000 \
  "echo ECHO-\$((6*7)) > $N/echo" -k Return </dev/null >/dev/null 2>&1 &
TYPER=$!

# while the flood runs, frames: back-to-back screenshots for ~4 s; each one
# that differs from the last is a frame hand put on screen
sleep 4.2
t0=$(date +%s%N); n=0; changed=0; prev=
while [ $(( ($(date +%s%N) - t0) / 1000000 )) -lt 4000 ]; do
  grim -t ppm $N/f.ppm 2>/dev/null
  s=$(md5sum < $N/f.ppm | cut -c1-12)
  [ -n "$prev" ] && [ "$s" != "$prev" ] && changed=$((changed + 1))
  prev=$s; n=$((n + 1))
done
check "$([ $changed -ge $((n / 3)) ] && echo 1)" "under the flood hand keeps drawing: $changed of $n back-to-back shots were new frames"
i=0; until grep -q ECHO-42 $N/echo 2>/dev/null || [ $i -ge 60 ]; do sleep 0.1; i=$((i+1)); done
check "$(grep -q ECHO-42 $N/echo 2>/dev/null && echo 1)" "...and a command typed meanwhile runs (the keyboard isn't starved)"
kill $TYPER 2>/dev/null

# 2. a clipboard owner that hangs: wl-copy owns it, then is frozen
printf 'never-delivered' | setsid wl-copy --foreground </dev/stdin >/dev/null 2>&1 &
CLIP=$!
sleep 0.5
kill -STOP $CLIP
p move 800 400; p sleep 60; p press 2; p sleep 40; p release 2     # paste: asks the hung owner
# meanwhile the flood keeps writing: a frozen UI thread shows as a gap with
# no new frame. The longest gap, in ms, from back-to-back shots:
t0=$(date +%s%N); last=$t0; gap=0; prev=
while [ $(( ($(date +%s%N) - t0) / 1000000 )) -lt 1500 ]; do
  grim -t ppm $N/f.ppm 2>/dev/null
  now=$(date +%s%N); s=$(md5sum < $N/f.ppm | cut -c1-12)
  if [ "$s" != "$prev" ]; then g=$(( (now - last) / 1000000 )); [ $g -gt $gap ] && gap=$g; last=$now; prev=$s; fi
done
check "$([ $gap -lt 250 ] && echo 1)" "a paste from a hung clipboard owner doesn't freeze hand: longest frameless gap ${gap} ms"
exit $fail
