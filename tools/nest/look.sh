#!/bin/sh
# Real window, isolated (tools/nest): with no title bar and no tab strip, a
# full-screen program's bars reach the window's edges, the window's buttons lie
# faint over its corner and are bright under the pointer, a click there is not
# the program's -- and window.sheen comes down with no bands in it.
#
#   tools/nest/look.sh [path/to/hand]
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
N=/tmp/hand-nest
fail=0
check() { if [ "$1" = 1 ]; then echo "ok    $2"; else echo "FAIL  $2"; fail=1; fi; }
until_() { i=0; until eval "$1" 2>/dev/null; do [ $i -ge "${2:-100}" ] && return 1; sleep 0.1; i=$((i+1)); done; }

"$HERE/session.sh" >/dev/null || exit 1
B=$N/bin; mkdir -p "$B"
wayland-scanner client-header "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.h" &&
wayland-scanner private-code "$HERE/wlr-virtual-pointer-unstable-v1.xml" "$B/vp.c" &&
sed 's|"wlr-virtual-pointer-unstable-v1-client-protocol.h"|"vp.h"|' "$HERE/nestptr.cpp" > "$B/nestptr.cpp" &&
gcc -c -O1 "$B/vp.c" -o "$B/vp.o" $(pkg-config --cflags wayland-client) &&
g++ -std=c++20 -O1 -I"$B" "$B/nestptr.cpp" "$B/vp.o" -o "$B/nestptr" $(pkg-config --cflags --libs wayland-client) || exit 1

export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0
WAYLAND_DISPLAY=$(ls $N/run | grep -E '^wayland-[0-9]+$' | head -1); export WAYLAND_DISPLAY
unset ZERO_WINDOW ZERO_TAB TMUX
cat > $N/prog <<EOF
#!/bin/sh
stty -icanon -echo
[ -e $N/bars ] || { printf '\033[?25l'; until [ -e $N/bars ]; do sleep 0.1; done; }
set -- \$(stty size)
printf '\033[?1049h\033[?25l\033[?1000h\033[?1006h\033[H\033[48;2;200;60;60m\033[K\033[%s;1H\033[K\033[0m' "\$1"
exec cat > $N/typed
EOF
chmod +x $N/prog
export SHELL=$N/prog
printf 'window {\n  sheen 1.0\n  opacity 1.0\n  decorations false\n}\ncursor {\n  blink false\n}\n' > $N/hand.vibe
export HAND_CONFIG=$N/hand.vibe
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
until_ "grep -q ready $N/ptr.log" 50
p() { echo "$*" >> $N/ptr.cmds; }
p move 800 700
setsid "$HAND" </dev/null >$N/hand.log 2>&1 &
H=$!
stop() {
  kill $H 2>/dev/null
  for q in $(pgrep -x hand) $(pgrep -x nestptr) $(pgrep -x tail) $(pgrep -x prog) $(pgrep -x cat) $(pgrep -x sleep); do
    { tr '\0' '\n' </proc/$q/environ; } 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done
  kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
[ -n "${KEEP:-}" ] && trap - EXIT
shot() { grim -t ppm $N/$1.ppm; }
settle() { sleep 0.4; shot $1; i=0; while [ $i -lt 30 ]; do sleep 0.1; shot _n; cmp -s $N/$1.ppm $N/_n.ppm && return; mv $N/_n.ppm $N/$1.ppm; i=$((i+1)); done; }
until_ "pgrep -x prog >/dev/null" 100; sleep 0.8

settle sheen
python3 - $N/sheen.ppm <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read().split(b'\n', 3); w, h = map(int, d[1].split()); px = d[3]
g = lambda x, y: px[(y*w+x)*3+1]
rows = [[g(x, y) for x in range(1500, 1564)] for y in range(40, 400)]      # bare paper, right of the pool's light
top, low = sum(rows[0])/64, sum(rows[-1])/64
flat = run = 0                                                            # rows of one colour, with light still to go
for r in rows:
    run = run + 1 if len(set(r)) == 1 and r[0] > min(rows[-1]) else 0
    flat = max(flat, run)
print(f"    (the light: {top:.1f} down to {low:.1f}; {flat} rows of one colour at most)")
sys.exit(0 if top - low > 5 and flat < 40 else 1)
EOF
check "$([ $? = 0 ] && echo 1 || echo 0)" "window.sheen comes down with no bands"

: > $N/bars
until_ "[ -e $N/typed ]" 50; settle rest
p move 14 10; settle hover
p move 800 500; settle away
python3 - $N/rest.ppm $N/hover.ppm $N/away.ppm > $N/look <<'EOF'
import sys
def load(p):
    d = open(p, 'rb').read().split(b'\n', 3); w, h = map(int, d[1].split()); return w, h, d[3]
w, h, a = load(sys.argv[1]); b = load(sys.argv[2])[2]; c = load(sys.argv[3])[2]
at = lambda p, x, y: tuple(p[(y*w+x)*3:(y*w+x)*3+3])
red = lambda q: q[0] > 150 and q[1] < 110 and q[2] < 110
edge = all(red(at(a, x, y)) for x in (200, 800, 1500) for y in (1, 4, h - 5, h - 2)) and all(red(at(a, x, y)) for x in (1, w - 2) for y in (h - 12,))
box = lambda s: (min(x for x, _ in s), min(y for _, y in s), max(x for x, _ in s), max(y for _, y in s)) if s else (-1, -1, -1, -1)
ref = at(a, 800, 8)
far = lambda q, r: max(abs(q[k] - r[k]) for k in range(3))
rest = [(x, y) for y in range(3, 20) for x in range(3, 200) if far(at(a, x, y), at(a, 800, y)) > 12]
moved = [(x, y) for y in range(h) if a[y*w*3:(y+1)*w*3] != b[y*w*3:(y+1)*w*3] for x in range(w) if far(at(a, x, y), at(b, x, y)) > 6]
bright = lambda p, s: max(far(at(p, x, y), at(a, 800, y)) for x, y in s) if s else 0
print(int(edge), *box(rest), *box(moved), bright(a, rest), bright(b, moved), int(a == c))
EOF
set -- $(cat $N/look); echo "    (at rest $2,$3..$4,$5 as strong as ${10}; under the pointer $6,$7..$8,$9 as strong as ${11})"
check "$1" "a full-screen program's bars reach the window's edges"
check "$([ "$2" -ge 0 ] && [ "$4" -lt 150 ] && [ "${10}" -lt "${11}" ] && echo 1 || echo 0)" "the window's buttons lie over the corner, faint until the pointer is on them"
check "$([ "$6" -ge 0 ] && [ "$8" -lt 200 ] && [ "$9" -lt 60 ] && echo 1 || echo 0)" "...and nothing else changes as it comes"
check "${12}" "...and are as they were once it goes"
p press 1; p release 1; until_ "[ -s $N/typed ]" 30
n=$(wc -c < $N/typed)
check "$([ "$n" -gt 0 ] && echo 1 || echo 0)" "a click on the page is the program's"
p move 14 10; p sleep 200; p press 1; p sleep 60; p release 1; sleep 1
check "$([ "$(wc -c < $N/typed)" = "$n" ] && echo 1 || echo 0)" "a click on the buttons is not"
exit $fail
