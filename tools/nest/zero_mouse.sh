#!/bin/sh
# Real window, isolated (tools/nest): under zero inline, a drag selects (and,
# with copy_on_select, copies) zero's output, with its chip; clicking zero's
# tabs (once, twice) shows no chip; a click on zero's ＋ reaches zero.
# Pasting in: tools/nest/paste.sh.
#
#   tools/nest/zero_mouse.sh [path/to/hand] [path/to/zero]
#
# Headless sway gives a virtual keyboard focus once: after the first wtype
# exits, the next one's keys never arrive. So all typing is ONE wtype call,
# with -s pauses inside it.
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
mkdir -p $N/config                                  # zero on its defaults, not your settings
printf 'mouse {\n  copy_on_select true\n}\n' > $N/hand.vibe
export HAND_CONFIG=$N/hand.vibe                     # hand on its defaults, copying on select
: > $N/ptr.cmds
setsid sh -c "tail -f $N/ptr.cmds | $B/nestptr" </dev/null >$N/ptr.log 2>&1 &
PTR=$!
i=0; until grep -q ready $N/ptr.log 2>/dev/null || [ $i -ge 30 ]; do sleep 0.1; i=$((i+1)); done
p() { echo "$*" >> $N/ptr.cmds; }
p move 800 700
env WAYLAND_DEBUG=client setsid "$HAND" </dev/null >$N/hand.log 2>&1 &   # (its requests logged: the pointer shapes it asks for)
HPID=$!
stop() {
  kill $HPID $PTR 2>/dev/null
  for q in $(pgrep -x zero) $(pgrep -x nestptr) $(pgrep -x tail) $(pgrep -x sh); do
    tr '\0' '\n' </proc/$q/environ 2>/dev/null | grep -q "ZERO_SOCKET=$N/\|XDG_RUNTIME_DIR=$N/run" && kill $q 2>/dev/null
  done 2>/dev/null
  [ -f $N/sway.pid ] && kill $(cat $N/sway.pid) 2>/dev/null
}
trap stop EXIT
[ -n "${KEEP:-}" ] && trap - EXIT
sleep 1.5
# everything typed, in one wtype: start zero, then a line to select, then the
# Return that names the ＋ tab (sent once the click below has opened its
# prompt)
setsid wtype -s 700 "env XDG_CONFIG_HOME=$N/config $ZERO new t" -k Return -s 3000 \
  "printf 'alpha beta gamma\\n'" -k Return -s 9000 -k Return </dev/null >/dev/null 2>&1 &
sleep 7
grim -t ppm $N/m0.ppm

# "alpha beta gamma": two text rows above zero's bar, found by its green ＋
python3 - "$N/m0.ppm" > $N/where <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read(); parts = d.split(b'\n', 3); w, h = map(int, parts[1].split()); px = parts[3]
green = lambda x, y: (lambda r, g, b: g > 150 and g > r + 40 and g > b + 40)(*px[(y*w+x)*3:(y*w+x)*3+3])
plus = [(x, y) for y in range(0, h, 2) for x in range(0, 600, 2) if green(x, y)]
if not plus: print(-1, -1, -1, -1); sys.exit()
py = sorted(y for _, y in plus)[len(plus) // 2]; px_ = sorted(x for x, _ in plus)[len(plus) // 2]
bg = px[(h // 2 * w + w - 300) * 3:(h // 2 * w + w - 300) * 3 + 3]
ink = lambda x, y: sum(abs(px[(y*w+x)*3+k] - bg[k]) for k in range(3)) > 120
# the cell height: the ＋ chip's row of green is one cell tall at most; read it
# from the prompt's text rows instead -- the gaps between ink bands repeat per row
rows = [y for y in range(0, py) if any(ink(x, y) for x in range(0, 500, 2))]
starts = [y for y in rows if y - 1 not in rows]
ch = sorted(b - a for a, b in zip(starts, starts[1:]))[len(starts) // 2 - 1] if len(starts) > 2 else 16
ym = py - 2 * ch                                    # [alpha beta gamma, $ prompt, bar]
xs = [x for x in range(0, 600) if ink(x, ym)]
print(xs[0], ym, px_, py)
EOF
read AX AY PX PY < $N/where
check "$([ "$AX" -ge 0 ] && echo 1)" "zero's bar and the line to select are on screen (line at $AX,$AY; ＋ at $PX,$PY)"

# 1. a drag across "alpha bet": selected by hand, copied on release
p move $((AX + 1)) $AY; p sleep 100; p press 1; p sleep 60
p move $((AX + 40)) $AY; p sleep 40; p move $((AX + 70)) $AY; p sleep 60; p release 1
sleep 0.8
grim -t ppm $N/drag.ppm
chip_px() { python3 - "$1" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read(); parts = d.split(b'\n', 3); w, h = map(int, parts[1].split()); px = parts[3]
# the selection chip's SEL badge: the scheme's blue (0x61afef One Dark, 0x6495ed others)
blue = {bytes.fromhex('61afef'), bytes.fromhex('6495ed')}
print(sum(1 for y in range(4, h, 2) for x in range(0, w, 2) if px[(y*w+x)*3:(y*w+x)*3+3] in blue))   # (row 0: hand's tab strip underline)
PY
}
DRAGCHIP=$(chip_px $N/drag.ppm)
GOT=$(timeout 2 wl-paste -n 2>/dev/null); [ -n "$GOT" ] || GOT=$(timeout 2 wl-paste -p -n 2>/dev/null)
check "$(echo "$GOT" | grep -q '^alpha' && echo 1)" "a drag over zero's output selects and copies it ('$GOT')"
check "$([ "$DRAGCHIP" -gt 30 ] && echo 1)" "...and shows the selection chip (the intent was to select)"
p move 800 700; p press 1; p sleep 40; p release 1                     # (a click elsewhere: no selection left)
sleep 0.5

# 2. a click on ＋: zero asks for the new tab's name, the queued Return takes
# the default, and zero has a second tab
TABS0=$(env XDG_CONFIG_HOME=$N/config "$ZERO" list --tsv 2>/dev/null | wc -l)
p move $PX $PY; p sleep 150; p press 1; p sleep 60; p release 1
sleep 4
TABS1=$(env XDG_CONFIG_HOME=$N/config "$ZERO" list --tsv 2>/dev/null | wc -l)
check "$([ "$TABS1" -gt "$TABS0" ] && echo 1)" "a click on zero's ＋ reaches zero: a new tab ($TABS0 -> $TABS1 lines in zero list)"

# 2b. dragging zero's second tab onto its first reorders them (zero's drag,
# not hand's selection): the tab with the alpha output moves second. (The
# typing above ends first: its last Return moves the bar down a row.)
i=0; while pgrep -x wtype >/dev/null && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done; sleep 0.5
grim -t ppm $N/bar2.ppm
read P2X P2Y <<EOF2
$(python3 - "$N/bar2.ppm" <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read(); parts = d.split(b'\n', 3); w, h = map(int, parts[1].split()); px = parts[3]
green = lambda x, y: (lambda r, g, b: g > 150 and g > r + 40 and g > b + 40)(*px[(y*w+x)*3:(y*w+x)*3+3])
plus = [(x, y) for y in range(0, h, 2) for x in range(0, 600, 2) if green(x, y)]
print(*(sorted(v)[len(v) // 2] for v in zip(*plus)) if plus else (-1, -1))
EOF
)
EOF2
first_tab() { env XDG_CONFIG_HOME=$N/config "$ZERO" list --tsv 2>/dev/null | awk -F'\t' '$1=="T"{print ($5 ~ /alpha/) ? "alpha" : "empty"; exit}'; }
BEFORE=$(first_tab)
L0=$(wc -l < $N/hand.log)
# the second tab sits just left of ＋, the first one ~12 cells further left
p move $((P2X - 50)) $P2Y; p sleep 150; p press 1; p sleep 80
p move $((P2X - 80)) $P2Y; p sleep 60; p move $((P2X - 120)) $P2Y; p sleep 60; p move $((P2X - 150)) $P2Y; p sleep 120; p release 1
sleep 1.2
grim -t ppm $N/tabdrag.ppm
AFTER=$(first_tab); TDCHIP=$(chip_px $N/tabdrag.ppm)
check "$([ "$BEFORE" = alpha ] && [ "$AFTER" = empty ] && [ "$TDCHIP" -lt 10 ] && echo 1)" "dragging zero's tab 2 onto tab 1 reorders them, with no selection (first tab: $BEFORE -> $AFTER; chip $TDCHIP px)"
# the pointer the compositor was asked for during the drag (cursor-shape
# protocol: 4 pointer, 9 text, 17 grabbing): zero's OSC 22 reaches the glass
SHAPES=$(tail -n +$L0 $N/hand.log | sed -n 's/.*wp_cursor_shape_device_v1#[0-9]*\.set_shape([0-9]*, \([0-9]*\)).*/\1/p' | tr '\n' ' ')
check "$(echo " $SHAPES" | grep -q ' 17 ' && echo 1)" "while a zero tab is dragged the pointer is a grabbing hand (OSC 22; shapes asked: $SHAPES)"

# 3. clicking zero's tab is zero's: hand shows no selection chip, for a
# click nor a double click (zero's rename; last: its prompt stays open)
# a click, and a double click, on zero's first tab (left of ＋): zero's;
# hand shows no selection chip for either
p move $((PX - 50)) $PY; p sleep 150; p press 1; p sleep 60; p release 1
sleep 0.8; grim -t ppm $N/tab1.ppm
p sleep 700; p press 1; p sleep 50; p release 1; p sleep 90; p press 1; p sleep 50; p release 1
sleep 0.8; grim -t ppm $N/tab2.ppm
C1=$(chip_px $N/tab1.ppm); C2=$(chip_px $N/tab2.ppm)
check "$([ "$C1" -lt 10 ] && [ "$C2" -lt 10 ] && echo 1)" "clicking (and double-clicking) a zero tab shows no selection chip ($C1, $C2 badge px)"
sleep 0.5
exit $fail
