#!/bin/sh
# Two windows of one computer, one keeper: the second asks for the first's tab
# on the tabs page (ctrl+shift+L, type its name, enter). The tab must move --
# typed keys reach its program from the second window -- and the first window
# must not be closed from under its user: its last tab stays as a still, with a
# card that takes it back. In its own headless sway (session.sh).
#   tools/nest/move_tab.sh [hand binary] [shot.ppm]     exit 0: moved
#   ALL=1: with shift+enter (every tab of that machine, here) instead of enter
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfg"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

cat > "$T/prog.sh" <<'EOF'
printf '\033]2;moveme\007first window: type a word\n'
: > "$1/ready"
while read -r word; do echo "$word" >> "$1/got"; echo "got $word"; done
EOF

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
tabs() { "$bin" keep --status 2>/dev/null | sed -n 's/^tabs *//p' | grep . || echo 0; }
windows() { swaymsg -t get_tree | grep -c '"app_id": "'; }

XDG_CONFIG_HOME="$T/cfg" setsid "$bin" -e "sh $T/prog.sh $T" </dev/null >"$T/log1" 2>&1 &
one=$!
n=0; while [ ! -e "$T/ready" ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log2" 2>&1 &
two=$!
n=0; while { [ "$(tabs)" -lt 2 ] || [ "$(windows)" -lt 2 ]; } && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
[ $n -lt 100 ] || { echo "  FAIL  two windows, two tabs: $(windows) windows, $(tabs) tabs"; bad=1; }
# the keeper lists the first window's tab by the title its program set (that window told it)
n=0; while ! "$bin" keep --status 2>/dev/null | grep -q moveme && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
if [ $n -lt 50 ]; then echo "  ok    the keeper lists the tab by its title"
else echo "  FAIL  the keeper never listed the tab as moveme"; bad=1; fi

# one wtype for the lot (headless sway passes on only the first one's keys):
# the tabs page, the tab's name, enter; then a word for its program
if [ -n "$ALL" ]; then
  wtype -s 900 -M ctrl -M shift -k l -m shift -m ctrl -s 700 moveme -s 700 -M shift -k Return -m shift -s 1500 carried -k Return
else
  wtype -s 900 -M ctrl -M shift -k l -m shift -m ctrl -s 700 moveme -s 700 -k Return -s 1500 carried -k Return
fi
n=0; while ! grep -qx carried "$T/got" 2>/dev/null && [ $n -lt 60 ]; do n=$((n+1)); nap 0.1; done
if grep -qx carried "$T/got" 2>/dev/null; then echo "  ok    the tab moved: the second window's keys reach its program"
else echo "  FAIL  the program never got the word typed in the second window"; bad=1; fi
nap 0.5
[ -n "$shot" ] && grim -t ppm "$shot"
w=$(windows)
if [ "$w" = 2 ] && kill -0 "$one" 2>/dev/null; then echo "  ok    the first window stays (its last tab: a window is not closed from under you), with the card"
else echo "  FAIL  $w windows after the move, not 2"; bad=1; fi
k=$(tabs)
if [ "$k" = 2 ]; then echo "  ok    both tabs still run"
else echo "  FAIL  $k tabs kept after the move, not 2"; bad=1; fi

keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
kill "$one" "$two" 2>/dev/null
# only a keeper of this session's own runtime folder
[ -n "$keeper" ] && tr '\0' '\n' < "/proc/$keeper/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$keeper"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
