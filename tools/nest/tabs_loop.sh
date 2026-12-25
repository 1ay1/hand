#!/bin/sh
# Two machines that reach each other, in a real window: this computer links
# farbox, and farbox links this computer back. Each lists the other's own
# tabs once -- 0.6.0 listed the other's copies of them too, round and round,
# and a new window opened every one of them.
#   - 30 tabs run on farbox; here they are 30, not 128, and stay 30
#   - a second window opens none of them (they are farbox's, in its background)
#   - the page (ctrl+shift+L), end: the list scrolls to its last row
#   - shift+del, shift+del: all of farbox's tabs are ended there
# farbox is a second keeper on this computer, reached as ssh reaches one (by
# its stdio). In its own headless sway (session.sh).
#   tools/nest/tabs_loop.sh [hand binary] [shot.ppm]     exit 0: all of it
#   OLD=path/to/hand-0.6.0: both keepers and the window start as that one, are
#   seen to multiply the tabs, and the binary is then replaced in place by
#   [hand binary]: the copies go, the window stays.
cd "$(dirname "$0")/../.." || exit 1
new=${1:-./build-rel/hand}
case "$new" in /*) ;; *) new="$PWD/$new" ;; esac
shot=${2:-}
T=$(mktemp -d); mkdir -p "$T/cfg"
bin=$T/hand; F=$T/far; N=30
bad=0
nap() { timeout "$1" tail -f /dev/null; }
cp "${OLD:-$new}" "$bin"

eval "export $(sh tools/nest/session.sh | tail -1)"; unset DISPLAY
case "$XDG_RUNTIME_DIR" in /tmp/hand-nest/*) ;; *) echo "not in the nested session"; exit 1 ;; esac
windows() { swaymsg -t get_tree | grep -c '"app_id": "'; }
here() { "$bin" keep --status 2>/dev/null | sed -n 's/^tabs *//p'; }
there() { "$bin" keep --address "$F/keep.sock" --status 2>/dev/null | sed -n 's/^tabs *//p'; }
own_there() { "$bin" keep --address "$F/keep.sock" --status 2>/dev/null | grep -c "  $F/t"; }
listed() { "$bin" keep --status 2>/dev/null | grep -c ' farbox: '; }
shown() { "$bin" keep --status 2>/dev/null | grep -c ' shown  farbox'; }

XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log" 2>&1 &
win=$!
n=0; while [ "$(windows)" -lt 1 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
n=0; while ! "$bin" keep --status 2>/dev/null | grep -q ' shown ' && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done

i=0; while [ $i -lt $N ]; do
  mkdir -p "$F/t$i"
  (cd "$F/t$i" && "$bin" keep --address "$F/keep.sock" --open -- sh -c 'echo far; exec cat' >/dev/null) || { echo "  FAIL  no tab could be started there"; bad=1; }
  i=$((i+1))
done
"$bin" keep --reach farbox -- "$bin" keep --stdio --address "$F/keep.sock" >"$T/reach" 2>&1
"$bin" keep --address "$F/keep.sock" --reach home -- "$bin" keep --stdio >"$T/back" 2>&1
nap 2

if [ -n "$OLD" ]; then
  echo "  ($("$bin" --version): $(here) tabs here, $(there) there, of $N and 1)"
  cp "$new" "$T/.new" && mv "$T/.new" "$bin"
  n=0; while { [ "$(here)" != $((N+1)) ] || [ "$(there)" != $((N+1)) ]; } && [ $n -lt 150 ]; do n=$((n+1)); nap 0.1; done
  if [ "$(here)" = $((N+1)) ] && [ "$(there)" = $((N+1)) ] && [ "$(windows)" = 1 ] && [ "$(own_there)" = $N ]; then
    echo "  ok    $("$bin" --version) replaces it in place: the copies go on both, the $N tabs run on, the window stays"
  else echo "  FAIL  after the new binary: $(here) here, $(there) there, $(own_there) of its own, $(windows) windows"; bad=1; fi
  nap 1
  # (the window is still the old program: the next one is the new)
  kill "$win" 2>/dev/null
  n=0; while [ "$(windows)" -gt 0 ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
  XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log" 2>&1 &
  win=$!
  n=0; while [ "$(windows)" -lt 1 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
  n=0; while ! "$bin" keep --status 2>/dev/null | grep -q ' shown ' && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
fi
if [ "$(here)" = $((N+1)) ] && [ "$(there)" = $((N+1)) ] && [ "$(listed)" = $N ]; then
  echo "  ok    each lists the other's tabs once: $N and 1 here, $N and 1 there"
else echo "  FAIL  $(here) tabs here ($(listed) as farbox's), $(there) there, of $N and 1"; bad=1; fi

# a second window: it opens what the last window had, not another machine's background
XDG_CONFIG_HOME="$T/cfg" setsid "$bin" </dev/null >"$T/log2" 2>&1 &
win2=$!
n=0; while [ "$(windows)" -lt 2 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.05; done
nap 1.5
if [ "$(windows)" = 2 ] && [ "$(shown)" = 0 ]; then echo "  ok    a second window opens none of farbox's tabs"
else echo "  FAIL  the second window took $(shown) of farbox's tabs ($(windows) windows)"; bad=1; fi
kill "$win2" 2>/dev/null
n=0; while [ "$(windows)" -gt 1 ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
nap 0.5

# one wtype for the lot (headless sway passes on only the first one's keys):
#   the page; end (the last row: the list scrolls); shift+del twice
wtype -s 900 -M ctrl -M shift -k l -m shift -m ctrl -s 900 -k End -s 1800 -M shift -k Delete -m shift -s 500 -M shift -k Delete -m shift &
nap 3
[ -n "$shot" ] && grim -t ppm "$shot"
n=0; while [ "$(own_there)" != 0 ] && [ $n -lt 100 ]; do n=$((n+1)); nap 0.1; done
if [ "$(own_there)" = 0 ] && [ "$(windows)" = 1 ]; then echo "  ok    shift+del twice on the page: all $N of farbox's tabs are ended there, and none of this computer's"
else echo "  FAIL  $(own_there) of farbox's $N tabs still run ($(windows) windows)"; bad=1
  "$bin" keep --status | sed -n '1,4p;/^places/,$p'; tail -n 6 "$XDG_RUNTIME_DIR"/hand/keep.sock.log 2>/dev/null; fi
[ -n "$shot" ] && { nap 0.6; grim -t ppm "${shot%.ppm}-after.ppm"; }

kill "$win" 2>/dev/null
n=0; while [ "$(windows)" -gt 0 ] && [ $n -lt 50 ]; do n=$((n+1)); nap 0.1; done
keeper=$("$bin" keep --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
fk=$("$bin" keep --address "$F/keep.sock" --status 2>/dev/null | sed -n 's/^keeper *pid \([0-9]*\).*/\1/p')
for p in $keeper $fk; do
  tr '\0' '\n' < "/proc/$p/environ" 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" && kill "$p"
done
kill "$(cat /tmp/hand-nest/sway.pid)"
rm -rf "$T"
exit $bad
