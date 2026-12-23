#!/bin/sh
# The driver gives the GPU up under an open window (a reset, a driver update,
# no memory), or refuses a frame: does the window go on showing what its
# program prints? In its own headless sway (session.sh), on a libvulkan that
# fails one call when told to (vkfault.c).
#   tools/nest/gpu_lost.sh [hand binary]        exit 0: every colour shown
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
T=$(mktemp -d); mkdir -p "$T/cfg" "$T/lib"
bad=0
nap() { timeout "$1" tail -f /dev/null; }
cc -shared -fPIC -O1 -o "$T/lib/libvulkan.so.1" tools/nest/vkfault.c || exit 1

# fills the screen with the colour named in $T/colour, once per change
cat > "$T/paint.sh" <<'EOF'
while :; do
  c=$(cat "$1/colour" 2>/dev/null)
  if [ -n "$c" ] && [ "$c" != "$was" ]; then printf '\033[48;2;%sm\033[2J\033[H' "$c"; was=$c; fi
  sleep 0.05
done
EOF

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
XDG_CONFIG_HOME="$T/cfg" HAND_KEEP=0 LD_LIBRARY_PATH="$T/lib" VKFAULT="$T/fault" \
  setsid "$bin" -e "sh $T/paint.sh $T" </dev/null >"$T/log" 2>&1 &
hand=$!

# the middle of the screen, as "r;g;b"
seen() { grim -t ppm -g '800,500 1x1' - 2>/dev/null | tail -c 3 | od -An -tu1 | awk '{ print $1 ";" $2 ";" $3 }'; }
shows() {   # colour, what for
  echo "$1" > "$T/colour.new"; mv "$T/colour.new" "$T/colour"
  n=0; while [ "$(seen)" != "$1" ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
  if [ $n -lt 50 ]; then echo "  ok    $2 (within $n x 0.1 s)"
  else echo "  FAIL  $2: the screen has $(seen), not $1"; bad=1; fi
}

shows "200;30;30" "before"
i=0
for f in "present -1000001004" "acquire -1000001004" "present -4" "acquire -1000000000" "submit -2" "wait -4"; do
  i=$((i+1))
  case $f in
    *-1000001004) ;;
    *) [ -n "$lost" ] && nap 10.5; lost=1 ;;   # sooner after the last, the window stays on the CPU
  esac
  echo "$f" > "$T/fault"
  shows "$((i*30));200;40" "$f"
  [ -e "$T/fault" ] && { echo "  FAIL  $f: the call was never made"; rm -f "$T/fault"; bad=1; }
  shows "$((i*30));40;200" "$f, the next change"
done
echo "present -4" > "$T/fault"; shows "10;220;220" "lost again within seconds: the CPU draws"
shows "220;220;10" "and goes on"
kill -0 "$hand" 2>/dev/null || { echo "  FAIL  the window is gone"; bad=1; }
grep -c "device is lost" "$T/log" | sed 's/^/  devices lost: /'
kill "$hand"; kill "$(cat /tmp/hand-nest/sway.pid)"
[ $bad = 0 ] || tail -20 "$T/log"
rm -rf "$T"
exit $bad
