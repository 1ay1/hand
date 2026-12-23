#!/bin/sh
# A tab with a long history, its window resized: does the program hear the new
# size? Its screen goes to the keeper as a checkpoint of megabytes a second
# after output rests, on the socket the size goes by too -- a size must never
# wait behind it. In its own headless sway (session.sh), with its own keeper.
#   tools/nest/resize_kept.sh [hand binary]        exit 0: told each time
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
T=$(mktemp -d); mkdir -p "$T/cfg"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

cat > "$T/long.sh" <<'EOF'
trap 'stty size > "$1/size"' WINCH
awk 'BEGIN { srand(1); for (i = 0; i < 40000; i++) printf "\033[3%dmline %d %d%d%d%d%d%d of a long session\r\n", i % 8, i, rand()*1e9, rand()*1e9, rand()*1e9, rand()*1e9, rand()*1e9, rand()*1e9 }'
stty size > "$1/size"; : > "$1/ready"
while :; do sleep 0.1; done
EOF

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
swaymsg -q output HEADLESS-1 resolution 1700x1366
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" -e "sh $T/long.sh $T" </dev/null >"$T/log" 2>&1 &
hand=$!
n=0; while [ ! -e "$T/ready" ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
# a second tab: a window of one sends no checkpoints while it is open. The key
# goes to this session's compositor by name, never to the user's.
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
tabs() { "$bin" keep --status 2>/dev/null | sed -n 's/^tabs *//p' | grep . || echo 0; }
# one wtype, and it waits: headless sway passes on only the first one's keys,
# and the window needs a moment to bind a keyboard that has just appeared
wtype -s 700 -M ctrl -M shift -k t -m shift -m ctrl
n=0; while [ "$(tabs)" -lt 2 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
[ $n -lt 100 ] || { echo "  FAIL  the second tab did not open"; bad=1; }
for w in 3400 1700 2600; do
  nap 2.5   # output rests: the checkpoint goes
  was=$(cat "$T/size"); swaymsg -q output HEADLESS-1 resolution ${w}x1366
  n=0; while [ "$(cat "$T/size")" = "$was" ] && [ $n -lt 40 ]; do n=$((n+1)); nap 0.1; done
  now=$(cat "$T/size")
  if [ "$now" != "$was" ]; then echo "  ok    window $w px: $was -> $now (within $n x 0.1 s)"
  else echo "  FAIL  window $w px: the program still has $was after 4 s"; bad=1; fi
done
keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
kill "$hand"
# only a keeper of this session's own runtime folder
[ -n "$keeper" ] && tr '\0' '\n' < "/proc/$keeper/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$keeper"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
