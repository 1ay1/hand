#!/bin/sh
# Two computers, two windows of different sizes: B has a tab in its window, and
# A's window asks for it on the tabs page (ctrl+shift+L, its name, enter). The
# tab must come at the size of A's window -- its program told so, and drawing
# for it -- not stay the size of the window it left (a box drawn for 122
# columns in a pane of 72 is a scrambled screen). B here is a second keeper on
# this computer with a runtime folder of its own, reached as ssh reaches one
# (by its stdio); both windows are in one headless sway (session.sh).
#   tools/nest/move_far.sh [hand binary] [shot.ppm]     exit 0: moved, at A's size
#   OLD=/path/to/hand: B runs that one (an older hand there)
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
there=${OLD:-$bin}
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfgA" "$T/cfgB" "$T/brun"; chmod 700 "$T/brun"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

cat > "$T/prog.sh" <<'EOF'
printf '\033]2;moveme\007a tab on B: type a word\n'
: > "$1/ready"
while read -r word; do echo "$word $(stty size)" >> "$1/got"; echo "got $word"; done
EOF

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
WL=$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY
B() { XDG_RUNTIME_DIR="$T/brun" WAYLAND_DISPLAY="$WL" "$@"; }
windows() { swaymsg -t get_tree | grep -c '"app_id": "'; }
size_of() { sed -n 's/^ *[0-9]* .* \([0-9]*\)×\([0-9]*\) .*/\2 \1/p' | head -1; }

XDG_CONFIG_HOME="$T/cfgB" B setsid "$there" -e "sh $T/prog.sh $T" </dev/null >"$T/logB" 2>&1 &
wb=$!
n=0; while [ ! -e "$T/ready" ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
n=0; while ! B "$there" keep --status 2>/dev/null | grep -q moveme && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
"$bin" keep --reach farbox -- env XDG_RUNTIME_DIR="$T/brun" "$there" keep --stdio >"$T/reach" 2>&1
grep -q 'up · 1 tab' "$T/reach" || { echo "  FAIL  B not linked with its tab: $(cat "$T/reach")"; bad=1; }
XDG_CONFIG_HOME="$T/cfgA" setsid "$bin" </dev/null >"$T/logA" 2>&1 &
wa=$!
n=0; while [ "$(windows)" -lt 2 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
swaymsg resize set width 600 px >/dev/null
nap 0.8
before=$(B "$there" keep --status 2>/dev/null | grep moveme | size_of)

# one wtype for the lot: the tabs page, the tab's name, enter; then a word for its program
wtype -s 300 -M ctrl -M shift -k l -m shift -m ctrl -s 800 moveme -s 800 -k Return -s 2500 carried -k Return
n=0; while ! grep -q '^carried ' "$T/got" 2>/dev/null && [ $n -lt 60 ]; do n=$((n+1)); nap 0.1; done
nap 0.3
[ -n "$shot" ] && grim -t ppm "$shot"
saw=$(sed -n 's/^carried //p' "$T/got" 2>/dev/null | head -1)
here=$("$bin" keep --status 2>/dev/null | grep 'farbox: ' | size_of)
if [ -n "$saw" ]; then echo "  ok    the tab moved to the other computer's window: its keys reach the program"
else echo "  FAIL  the program never got the word typed in A's window"; bad=1; fi
if [ -n "$saw" ] && [ "$saw" = "$here" ] && [ "$saw" != "$before" ]; then
  echo "  ok    ...at that window's size: the program draws for $(echo "$here" | awk '{print $2"×"$1}') (it was $(echo "$before" | awk '{print $2"×"$1}') in B's window)"
else echo "  FAIL  the program sees \"$saw\" (rows cols); A's window is \"$here\", B's was \"$before\""; bad=1; fi

kill "$wa" "$wb" 2>/dev/null
# only keepers of this run: this session's own, and B's
for r in "$XDG_RUNTIME_DIR" "$T/brun"; do
  k=$(XDG_RUNTIME_DIR="$r" "$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
  [ -n "$k" ] && tr '\0' '\n' < "/proc/$k/environ" | grep -qx "XDG_RUNTIME_DIR=$r" && kill "$k"
done
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
