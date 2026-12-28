#!/bin/sh
# Real window, isolated (tools/nest): an input method composing into a terminal
# nothing has clicked. What is composed shows at the cursor (and where a program
# hid the cursor), the method's popup is under it, and only what is committed
# reaches the program.
#
#   tools/nest/ime.sh [path/to/hand]
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
HAND=$(realpath "${1:-$HERE/../../build/hand}")
N=/tmp/hand-nest
fail=0
check() { if [ "$1" = 1 ]; then echo "ok    $2"; else echo "FAIL  $2"; fail=1; fi; }
until_() { i=0; until eval "$1" 2>/dev/null; do [ $i -ge "${2:-100}" ] && return 1; sleep 0.1; i=$((i+1)); done; }

"$HERE/session.sh" >/dev/null || exit 1
B=$N/bin; mkdir -p "$B"
wayland-scanner client-header "$HERE/input-method-unstable-v2.xml" "$B/im2.h" &&
wayland-scanner private-code "$HERE/input-method-unstable-v2.xml" "$B/im2.c" &&
gcc -c -O1 "$B/im2.c" -o "$B/im2.o" $(pkg-config --cflags wayland-client) &&
g++ -std=c++20 -O1 -I"$B" "$HERE/nestime.cpp" "$B/im2.o" -o "$B/nestime" $(pkg-config --cflags --libs wayland-client) || exit 1

export XDG_RUNTIME_DIR=$N/run HAND_KEEP_DISK=0
WAYLAND_DISPLAY=$(ls $N/run | grep -E '^wayland-[0-9]+$' | head -1); export WAYLAND_DISPLAY
unset ZERO_WINDOW ZERO_TAB TMUX
cat > $N/prog <<EOF
#!/bin/sh
stty -icanon -echo
printf 'name: '
head -c 6 > $N/typed; : > $N/one
printf '\033[?25l\r\n\r\n\r\n\r\nhidden: '
head -c 3 > $N/hidden; : > $N/two
sleep 60
EOF
chmod +x $N/prog
export SHELL=$N/prog
printf 'cursor {\n  blink false\n}\n' > $N/hand.vibe
export HAND_CONFIG=$N/hand.vibe
: > $N/ime.cmds
setsid sh -c "tail -f $N/ime.cmds | $B/nestime" </dev/null >$N/ime.log 2>&1 &
until_ "grep -q ready $N/ime.log" 50 || { echo "the input method did not start"; cat $N/ime.log; }
# a keyboard for the seat: without one the compositor has nothing to focus a window with
setsid wtype -s 90000 </dev/null >/dev/null 2>&1 &
setsid env WAYLAND_DEBUG=client "$HAND" </dev/null >$N/hand.log 2>&1 &
H=$!
stop() {
  kill $H 2>/dev/null
  for q in $(pgrep -x hand) $(pgrep -x nestime) $(pgrep -x tail) $(pgrep -x prog) $(pgrep -x sleep) $(pgrep -x wtype); do
    { tr '\0' '\n' </proc/$q/environ; } 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done
  kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
[ -n "${KEEP:-}" ] && trap - EXIT

im() { echo "$*" >> $N/ime.cmds; }
# where the picture changed (without the popup's magenta), and where the popup is
look() { python3 - "$1" "$2" <<'EOF'
import sys
def load(p):
    d = open(p, 'rb').read().split(b'\n', 3); w, h = map(int, d[1].split()); return w, h, d[3]
w, h, a = load(sys.argv[1]); _, _, b = load(sys.argv[2])
mag = lambda p, i: p[i] > 240 and p[i+1] < 15 and p[i+2] > 240
ch, pop = [], []
for y in range(h):
    if a[y*w*3:(y+1)*w*3] == b[y*w*3:(y+1)*w*3] and b'\xff\x00\xff' not in b[y*w*3:(y+1)*w*3]: continue
    for x in range(w):
        i = (y*w+x)*3
        if mag(b, i): pop.append((x, y))
        elif not mag(a, i) and max(abs(a[i+k]-b[i+k]) for k in range(3)) > 40: ch.append((x, y))
box = lambda s: (min(x for x, _ in s), min(y for _, y in s), max(x for x, _ in s), max(y for _, y in s)) if s else (-1, -1, -1, -1)
print(*box(ch), *box(pop))
EOF
}
shot() { grim -t ppm $N/$1.ppm; }
# the picture as it stands once two in a row are the same
settle() { shot $1; i=0; while [ $i -lt 30 ]; do sleep 0.1; shot _n; cmp -s $N/$1.ppm $N/_n.ppm && return; mv $N/_n.ppm $N/$1.ppm; i=$((i+1)); done; }
under() { [ "$1" -ge 0 ] && [ "$5" -ge 0 ] && [ "$6" -ge "$(($4 - 6))" ] && [ "$6" -le "$(($4 + 40))" ] && [ "$5" -ge "$(($1 - 12))" ] && [ "$5" -le "$(($3 + 12))" ] && echo 1 || echo 0; }

until_ "[ \"\$(tail -1 $N/ime.log)\" = on ]" 150 && on=1 || on=0
check $on "the input method is on in a terminal nothing has clicked"
settle i0
im preedit こん
settle i1
set -- $(look $N/i0.ppm $N/i1.ppm); echo "    (composed at $1,$2..$3,$4; the popup at $5,$6)"
check "$([ "$1" -ge 0 ] && [ $(($3 - $1)) -lt 120 ] && echo 1 || echo 0)" "what is composed shows at the cursor"
check "$(under "$@")" "the method's popup is under it"
check "$([ ! -s $N/typed ] && echo 1 || echo 0)" "nothing of it reaches the program"
im commit 今日
until_ "[ -e $N/one ]" 50
check "$([ "$(cat $N/typed 2>/dev/null)" = 今日 ] && echo 1 || echo 0)" "what is committed does"
settle i2
im preedit ´
settle i3
set -- $(look $N/i2.ppm $N/i3.ppm); echo "    (composed at $1,$2..$3,$4; the popup at $5,$6)"
check "$([ "$1" -ge 0 ] && [ $(($3 - $1)) -lt 120 ] && echo 1 || echo 0)" "it shows where the program hid the cursor"
check "$(under "$@")" "...with the popup under it there"
im preedit
settle i4
check "$(cmp -s $N/i2.ppm $N/i4.ppm && echo 1 || echo 0)" "a composition given up leaves the picture as it was"
im commit 本
until_ "[ -e $N/two ]" 50
check "$([ "$(cat $N/hidden 2>/dev/null)" = 本 ] && echo 1 || echo 0)" "a commit after it is typed"
exit $fail
