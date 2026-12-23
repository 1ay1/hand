#!/bin/sh
# A compositor that freezes, and one that dies while frozen, under a hand that
# is drawing all the time. hand must keep running its loop (the program's
# output is read, SIGTERM is taken), pick up where it was when the compositor
# comes back, and leave when it is gone -- never sit in a wait for a buffer
# that only the compositor can give back. In its own headless sway
# (session.sh); nothing of the user's session is touched.
#   tools/nest/frozen.sh [hand binary]        exit 0: all three hold
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
T=$(mktemp -d); mkdir -p "$T/cfg" "$T/home"
bad=0
nap() { timeout "$1" tail -f /dev/null; }
alive() { kill -0 "$1" 2>/dev/null; }
left() { n=0; while alive "$1" && [ $n -lt 40 ]; do n=$((n+1)); nap 0.1; done; ! alive "$1"; }
say() { if [ "$1" = 0 ]; then echo "  ok    $2"; else echo "  FAIL  $2"; bad=1; fi; }

# prints without end, and counts its lines in a file: a hand that stops
# reading blocks it, and the count stands still
cat > "$T/busy.sh" <<'EOF'
i=0
while :; do
  i=$((i+1)); printf 'line %d ------------------------------------------------\n' $i
  [ $((i % 500)) = 0 ] && echo $i > "$1"
done
EOF

start() {
  rm -f "$T/count"
  eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
  sway=$(cat /tmp/hand-nest/sway.pid)
  XDG_CONFIG_HOME="$T/cfg" HAND_KEEP=0 setsid "$bin" -e "sh $T/busy.sh $T/count" </dev/null >"$T/log" 2>&1 &
  hand=$!
  n=0; while [ ! -s "$T/count" ] && [ $n -lt 80 ]; do n=$((n+1)); nap 0.1; done
  nap 1
  kill -STOP "$sway"; nap 1
}
stop() { kill -9 "$hand" "$sway" 2>/dev/null; wait "$hand" 2>/dev/null; }

start
a=$(cat "$T/count"); nap 1.5; b=$(cat "$T/count")
[ "$b" -gt "$a" ]; say $? "frozen: the program's output is still read ($a -> $b lines in 1.5 s)"
kill -CONT "$sway"; nap 1
grim -t ppm "$T/1.ppm"; nap 0.5; grim -t ppm "$T/2.ppm"
! cmp -s "$T/1.ppm" "$T/2.ppm"; say $? "thawed: the window draws again"
kill -STOP "$sway"; nap 1; kill -9 "$sway"
left "$hand"; say $? "compositor gone while frozen: hand leaves"
stop

start
kill "$hand"; left "$hand"; say $? "frozen: SIGTERM ends it"
stop

rm -rf "$T"
exit $bad
