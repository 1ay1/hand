#!/bin/sh
# tools/bench/vs.sh -- hand against every other terminal on this machine, on
# the same workloads, in an isolated headless sway (tools/nest/session.sh: its
# own outputs and sockets, nothing of the user's desktop).
#
#   tools/bench/vs.sh [OUT_DIR] [TERMINAL...]
#
# Each terminal opens full-output (1600x1000, tiled), with the same face and
# size (DejaVu Sans Mono 12 pt = 16 px), everything else its defaults, and
# runs vtebench (github.com/alacritty/vtebench) inside itself: vtebench
# writes each benchmark's bytes to its own stdout and times how long the
# terminal takes to take them. Lower is faster. The grid each one got is
# recorded too (`stty size`), since a bigger grid is more work.
#
# Env: VTEBENCH (binary), VTEBENCH_DIR (its benchmarks/), SECS (per benchmark,
# default 10), HAND (binary, default build-rel/hand), PIN_TERM / PIN_BENCH
# (taskset: a CPU mask for the terminal, a CPU list for vtebench; unpinned
# by default).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-/tmp/hand-vs}
[ $# -gt 0 ] && shift
terms=${*:-"hand alacritty kitty ghostty wezterm foot rio konsole xterm st contour"}
VTEBENCH=${VTEBENCH:-/tmp/vtebench/target/release/vtebench}
VTEBENCH_DIR=${VTEBENCH_DIR:-/tmp/vtebench/benchmarks}
SECS=${SECS:-10}
HAND=${HAND:-$root/build-rel/hand}
FONT="DejaVu Sans Mono"
mkdir -p "$out"
out=$(cd "$out" && pwd)

eval "export $(sh "$root/tools/nest/session.sh" | tail -1)"
trap 'kill $(cat /tmp/hand-nest/sway.pid) 2>/dev/null || true' EXIT INT TERM
swaymsg -q 'xwayland enable' 2>/dev/null || true

# per-terminal config homes, so nobody's own config leaks in
cfg="$out/config"
rm -rf "$cfg"; mkdir -p "$cfg/hand" "$cfg/rio"
cat > "$cfg/hand/hand.vibe" <<EOF
font {
  family "$FONT"
  size 16.0
}
window {
  padding 2
}
shell {
  marks false
}
EOF
cat > "$cfg/rio/config.toml" <<EOF
[fonts]
family = "$FONT"
size = 16
EOF

run=$out/run.sh   # what every terminal runs: the grid, then vtebench
cat > "$run" <<EOF
#!/bin/sh
t=\$1
# the compositor tiles the window right after it maps: wait for the grid to
# hold still for half a second (bounded: 5 s) before measuring anything
prev= same=0 i=0
while [ \$i -lt 50 ] && [ \$same -lt 5 ]; do
    cur=\$(stty size)
    if [ "\$cur" = "\$prev" ]; then same=\$((same + 1)); else same=0; prev=\$cur; fi
    sleep 0.1; i=\$((i + 1))
done
stty size > "$out/\$t.size"
${PIN_BENCH:+taskset -c $PIN_BENCH} "$VTEBENCH" -s -b "$VTEBENCH_DIR" --max-secs $SECS --dat "$out/\$t.dat" 2> "$out/\$t.log"
echo \$? > "$out/\$t.done"
EOF
chmod +x "$run"

launch() {   # TERMINAL: its command line, running $run
    t=$1 r="$run $1"
    case "$t" in
        hand)      echo "env XDG_CONFIG_HOME=$cfg HAND_KEEP=0 ${HAND_ENV:-} $HAND -e '$r'" ;;
        alacritty) echo "alacritty --config-file /dev/null -o 'font.normal.family=\"$FONT\"' -o font.size=12 -e $r" ;;
        kitty)     echo "kitty --config NONE -o 'font_family=$FONT' -o font_size=12 $r" ;;
        ghostty)   echo "ghostty --config-default-files=false '--font-family=$FONT' --font-size=12 -e $r" ;;
        wezterm)   echo "wezterm -n --config 'font=wezterm.font(\"$FONT\")' --config font_size=12 start --always-new-process -- $r" ;;
        foot)      echo "foot -c /dev/null -f '$FONT:size=12' $r" ;;
        rio)       echo "env XDG_CONFIG_HOME=$cfg rio -e $r" ;;
        konsole)   echo "konsole --separate --nofork -p 'Font=$FONT,12' -e $r" ;;
        xterm)     echo "xterm -fa '$FONT' -fs 12 -e $r" ;;
        st)        echo "st -f '$FONT:size=12' -e $r" ;;
        contour)   echo "contour terminal -- $r" ;;
        *)         return 1 ;;
    esac
}

for t in $terms; do
    command -v "$t" >/dev/null 2>&1 || [ "$t" = hand ] || { echo "$t: not installed"; continue; }
    rm -f "$out/$t.done" "$out/$t.dat" "$out/$t.size" "$out/$t.log"
    cmd=$(launch "$t") || { echo "$t: no launcher"; continue; }
    [ -n "${PIN_TERM:-}" ] && cmd="taskset $PIN_TERM $cmd"   # a hex mask: sway splits commands at commas
    swaymsg -q "exec $cmd"
    # bounded: 12 benchmarks x SECS, plus warmups and startup
    limit=$((12 * SECS * 2 + 60)); waited=0
    until [ -f "$out/$t.done" ] || [ $waited -ge $limit ]; do
        timeout 1 tail -f /dev/null 2>/dev/null || true
        waited=$((waited + 1))
    done
    if [ -f "$out/$t.done" ]; then echo "$t: done ($(cat "$out/$t.size") grid, ${waited}s)"
    else echo "$t: timed out after ${limit}s"; fi
    swaymsg -q '[app_id=".*"] kill; [class=".*"] kill' 2>/dev/null || true
    # gone before the next one opens: a window still closing would share
    # the output with it, and the next terminal would get half the grid
    gone=0
    while [ $gone -lt 20 ] && swaymsg -t get_tree | grep -qE '"(app_id|class)": "[^"]'; do
        timeout 1 tail -f /dev/null 2>/dev/null || true
        gone=$((gone + 1))
    done
done
python3 "$here/report.py" "$out" $terms
