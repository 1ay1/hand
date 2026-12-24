#!/bin/sh
# The tabs page's live preview, in a real window: a tab that runs on another
# machine and that no window shows is selected on the page (ctrl+shift+L, its
# name) -- and its screen is there beside the list, moving as its program
# prints, and its row says its last line, while the tab stays where it is: not
# attached, not taken, not resized.
# The other machine here is a second keeper on this computer, reached as ssh
# reaches one (by its stdio); its tab prints a counter ten times a second.
# In its own headless sway (session.sh).
#   tools/nest/tabs_preview.sh [hand binary] [shot.ppm]     exit 0: live, and not taken
#   VIA="ssh -T host": the other machine is that host's hand (a keeper of its own there)
cd "$(dirname "$0")/../.." || exit 1
bin=${1:-./build-rel/hand}
case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfg"
bad=0
nap() { timeout "$1" tail -f /dev/null; }

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac

if [ -n "$VIA" ]; then
  F=/tmp/hand-nest-far-$$
  far() { $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; $1"; }
  there="hand"
else
  F=$T/far
  far() { sh -c "$1"; }
  there="$bin"
fi
# the window first: one that starts later opens the tabs no window shows, and this
# tab is to stay in the background
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while [ "$(swaymsg -t get_tree | grep -c '"app_id": "')" -lt 1 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
n=0; while ! "$bin" keep --status 2>/dev/null | grep -q ' shown ' && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done

far "mkdir -p $F/ticker"
far "cd $F/ticker && $there keep --address $F/keep.sock --open -- sh -c 'n=0; while :; do n=\$((n+1)); printf \"\\\\rticker %06d  \" \$n; sleep 0.1; done'" >/dev/null ||
  { echo "  FAIL  no tab could be started there"; bad=1; }
if [ -n "$VIA" ]; then
  # shellcheck disable=SC2086
  "$bin" keep --reach farbox -- $VIA "PATH=\"\$PATH:\$HOME/.local/bin:\$HOME/bin\"; exec hand keep --stdio --address $F/keep.sock" >"$T/reach" 2>&1
else
  "$bin" keep --reach farbox -- "$bin" keep --stdio --address "$F/keep.sock" >"$T/reach" 2>&1
fi
grep -q 'up · 1 tab' "$T/reach" || { echo "  FAIL  not linked with its tab: $(cat "$T/reach")"; bad=1; }

# one wtype for the lot (headless sway passes on only the first one's keys): the page, the tab's folder
wtype -s 900 -M ctrl -M shift -k l -m shift -m ctrl -s 600 ticker
nap 1.2
grim -t ppm "$T/a.ppm"; nap 0.5; grim -t ppm "$T/b.ppm"; nap 1.6; grim -t ppm "$T/c.ppm"
[ -n "$shot" ] && cp "$T/b.ppm" "$shot"
# the preview is the right half of the page: there, and only there, the two shots differ
size=$(sed -n 2p "$T/a.ppm"); wd=${size% *}; ht=${size#* }
hdr=$(head -n 3 "$T/a.ppm" | wc -c)
pixels() { tail -c +$((hdr + 1)) "$1" | od -An -v -tu1 -w$((wd * 3)); }
right() { pixels "$1" | awk -v from=$((wd * 3 / 2)) '{ s = ""; for (i = from; i <= NF; i++) s = s $i " "; print s }' | cksum; }
left() { pixels "$1" | awk -v to=$((wd * 6 / 5)) '{ s = ""; for (i = 1; i <= to; i++) s = s $i " "; print s }' | cksum; }
if [ "$(right "$T/a.ppm")" != "$(right "$T/b.ppm")" ]; then echo "  ok    the selected tab's screen is in the page, and it moves as its program prints there (${wd}x${ht} window)"
else echo "  FAIL  the preview did not change in half a second: not live (or not there)"; bad=1; fi
# ...and the list is the left: the tab's row says its last line (a glance, every second)
if [ "$(left "$T/a.ppm")" != "$(left "$T/c.ppm")" ]; then echo "  ok    ...and its row in the list says what it prints, a second or so behind"
else echo "  FAIL  the tab's row did not change in two seconds: it does not say what the tab shows"; bad=1; fi
# looked at, not taken: no window shows it, and it is the size it was started at
line=$("$bin" keep --status 2>/dev/null | grep ' farbox: ')
case "$line" in *" 80×24 "*" free "*) echo "  ok    it was looked at, not taken: still in the background there, still 80x24" ;;
  *) echo "  FAIL  the tab was touched: $line"; bad=1 ;; esac

kill "$win" 2>/dev/null
keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
[ -n "$keeper" ] && tr '\0' '\n' < "/proc/$keeper/environ" | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$keeper"
fk=$(far "$there keep --address $F/keep.sock --status" 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
[ -n "$fk" ] && [ "$fk" != "$keeper" ] && far "kill $fk"
[ -n "$VIA" ] && far "rm -rf $F"
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
