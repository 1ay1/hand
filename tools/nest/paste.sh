#!/bin/sh
# Real window, isolated (tools/nest): another app's clipboard pastes into hand
# with a middle click (read off the UI thread, on mayag's clipboard lane).
# The shell gets it bracketed -- text on the prompt, run by Return.
#
#   tools/nest/paste.sh [path/to/hand]
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
N=/tmp/hand-nest
cd "$HOME"                                          # (session.sh recreates $N: never run from inside it)
"$HERE/session.sh" >/dev/null || exit 1
B=$N/bin; mkdir -p "$B"
wayland-scanner client-header "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.h" &&
wayland-scanner private-code "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.c" &&
sed 's|"wlr-virtual-pointer-unstable-v1-client-protocol.h"|"vp.h"|' "$HERE/nestptr.cpp" > "$B/nestptr.cpp" &&
gcc -c -O1 "$B/vp.c" -o "$B/vp.o" $(pkg-config --cflags wayland-client) &&
g++ -std=c++20 -O1 -I"$B" "$B/nestptr.cpp" "$B/vp.o" -o "$B/nestptr" $(pkg-config --cflags --libs wayland-client) || exit 1
export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0 WAYLAND_DISPLAY=wayland-1 SHELL=/bin/sh PS1='$ ' ENV=
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
PTR=$!
sleep 0.5
echo "move 800 400" >> $N/ptr.cmds
setsid "$HAND" </dev/null >$N/hand.log 2>&1 &
H=$!
stop() {
  kill $H $PTR 2>/dev/null
  for q in $(pgrep -x nestptr) $(pgrep -x tail) $(pgrep -x wl-copy); do
    tr '\0' '\n' </proc/$q/environ 2>/dev/null | grep -q "XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done 2>/dev/null
  kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
sleep 3
printf 'echo pasted-%s > %s/pasted\n' '$((6*7))' "$N" > $N/clip.txt
setsid sh -c "timeout 20 wl-copy --foreground < $N/clip.txt" </dev/null >/dev/null 2>&1 &
sleep 0.6
# one wtype (headless sway honours only the first): a line first (the
# keyboard focus, the shell's prompt), then a Return after the paste
setsid wtype -s 300 "echo warm > $N/warm" -k Return -s 2500 -k Return </dev/null >/dev/null 2>&1 &
sleep 1.2
echo "press 2" >> $N/ptr.cmds; echo "sleep 40" >> $N/ptr.cmds; echo "release 2" >> $N/ptr.cmds
sleep 3
if grep -q pasted-42 $N/pasted 2>/dev/null; then
  echo "ok    another app's copy pastes into hand (middle click), and runs on Return"; exit 0
fi
echo "FAIL  another app's copy pastes into hand (middle click), and runs on Return"; exit 1
