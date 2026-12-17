#!/bin/sh
# tools/demo.sh -- film hand's demo tour (src/cli/demo.cpp) and put it on a desktop.
#
#   tools/demo.sh [out.mp4]
#
# 1. hand --shot demo plays the tour headless, in real shells, and writes every
#    frame (60 a second of the tour's clock) into a fifo; ffmpeg keeps them
#    losslessly, with the window's alpha (window.mkv).
# 2. The captions become pills (tools/demo_captions.swift).
# 3. The window goes onto a moving desktop -- one of macOS's aerial wallpapers
#    if there is one, else a gradient -- the desktop blurred behind the glass as
#    the compositor would (window.blur), a shadow under it, the captions below.
#
# Env: HAND (the binary, build-rel/hand), DEMO_DIR (/tmp/hand-demo), DEMO_W /
# DEMO_H (the window, logical px: 1040x600), DEMO_BG (a video or image for the
# desktop), DEMO_BG_AT (seconds into it), DEMO_BLUR (gaussian sigma, device px),
# HAND_DEMO_ONLY (a subset of the tour: shell,scroll,find,hints,select,tabs,settings).
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/hand-demo.mp4}
hand=${HAND:-$root/build-rel/hand}
dir=${DEMO_DIR:-/tmp/hand-demo}
ww=${DEMO_W:-1040}
wh=${DEMO_H:-600}
dpi=2
cw=2560
ch=1440
pw=$((ww * dpi))
ph=$((wh * dpi))
wx=$(((cw - pw) / 2))
wy=90
blur=${DEMO_BLUR:-30}

mkdir -p "$dir"
rm -f "$dir/frames.fifo" "$dir"/cap_*.png
mkfifo "$dir/frames.fifo"

# the shells: fish with a plain prompt and no greeting, history or theme of
# this machine's (its own config and data dirs, for this run only)
mkdir -p "$dir/xdg/config/fish" "$dir/xdg/data"
rm -rf "$dir/xdg/data/fish"
cat > "$dir/xdg/config/fish/config.fish" <<'EOF'
set -g fish_greeting
function fish_prompt
    set -l st $status
    set_color 89b4fa; printf '%s' (prompt_pwd)
    set_color f5c2e7; printf '%s' (fish_git_prompt ' %s')
    if test $st -ne 0; set_color f38ba8; printf ' [%s]' $st; end
    set_color cba6f7; printf ' \u276f '; set_color normal
end
EOF

# ── 1. the tour, filmed ────────────────────────────────────────────────────────
if [ -z "${DEMO_REUSE:-}" ]; then
ffmpeg -v error -y -f rawvideo -pix_fmt rgba -s "${pw}x${ph}" -r 60 -i "$dir/frames.fifo" \
    -c:v ffv1 -level 3 -pix_fmt bgra "$dir/window.mkv" &
enc=$!
(cd "$root" && XDG_CONFIG_HOME="$dir/xdg/config" XDG_DATA_HOME="$dir/xdg/data" SHELL=$(command -v fish || echo "$SHELL") \
    HAND_CONFIG="$dir/xdg/config/hand/hand.vibe" HAND_SHOT_DPI=$dpi HAND_DEMO_OUT="$dir/frames.fifo" HAND_DEMO_CAPTIONS="$dir/captions.txt" \
    "$hand" --png "$dir/last.png" --shot demo --size "${ww}x${wh}")
wait $enc
fi

# ── 2. the captions ────────────────────────────────────────────────────────────
swift "$root/tools/demo_captions.swift" "$dir/captions.txt" "$dir" $dpi

# ── 3. onto the desktop ───────────────────────────────────────────────────────
dur=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$dir/window.mkv")
dur=${DEMO_T:-$dur}
bg=${DEMO_BG:-}
if [ -z "$bg" ]; then
    for f in "$HOME/Library/Application Support/com.apple.wallpaper/aerials/videos/"*.mov; do
        [ -f "$f" ] && bg=$f && break
    done
fi
if [ -n "$bg" ]; then
    # decoded once into a desktop-sized 60 fps intermediate (the aerials are
    # 4K 10-bit HEVC at 240 fps: the slow part, kept out of the composite and cached)
    at=${DEMO_BG_AT:-30}
    key=$(printf '%s %s %s %sx%s' "$bg" "$at" "$dur" "$cw" "$ch" | cksum | cut -d' ' -f1)
    if [ ! -f "$dir/bg-$key.mp4" ]; then
        ffmpeg -v error -stats -y -hwaccel videotoolbox -hwaccel_output_format videotoolbox_vld -ss "$at" -t "$dur" -i "$bg" -an \
            -vf "fps=60,scale_vt=w=${cw}:h=${ch},hwdownload,format=p010le,format=yuv420p" -c:v h264_videotoolbox -b:v 40M "$dir/bg-$key.mp4" ||
        ffmpeg -v error -stats -y -ss "$at" -t "$dur" -i "$bg" -an \
            -vf "fps=60,scale=${cw}:${ch}:force_original_aspect_ratio=increase,crop=${cw}:${ch},format=yuv420p" -c:v libx264 -preset veryfast -crf 14 "$dir/bg-$key.mp4"
    fi
    set -- -i "$dir/bg-$key.mp4"
else
    set -- -f lavfi -t "$dur" -i "gradients=s=${cw}x${ch}:c0=0x1d2b64:c1=0xf8cdda:c2=0x5f2c82:n=3:speed=0.004"
fi

# the shadow: one still, drawn once, the window's size and a margin
m=160
ffmpeg -v error -y -f lavfi -i "color=black@0:s=$((pw + 2 * m))x$((ph + 2 * m)),format=rgba" -frames:v 1 \
    -vf "drawbox=x=$m:y=$((m + 22)):w=$pw:h=$ph:color=black@0.6:t=fill,gblur=sigma=44" "$dir/shadow.png"

# the desktop, moving; under the window it is blurred (at a quarter size: the
# same gaussian, 16x less work) as the compositor blurs it behind the glass
qw=$((pw / 4))
qh=$((ph / 4))
qs=$(echo "$blur / 4" | bc -l)
inputs="-i $dir/window.mkv -loop 1 -framerate 60 -i $dir/shadow.png"
graph="[0:v]fps=60,scale=${cw}:${ch}:force_original_aspect_ratio=increase:flags=bicubic,crop=${cw}:${ch},setpts=PTS-STARTPTS,format=yuv420p,split=2[bg][bgc];"
graph="$graph[bgc]crop=${pw}:${ph}:${wx}:${wy},scale=${qw}:${qh}:flags=area,gblur=sigma=${qs}:steps=3,scale=${pw}:${ph}:flags=bicubic[blur];"
graph="$graph[2:v]format=yuva420p[sh];[bg][sh]overlay=$((wx - m)):$((wy - m)):shortest=1[b1];[b1][blur]overlay=${wx}:${wy}[b2];"
graph="$graph[1:v]format=yuva420p[win];[b2][win]overlay=${wx}:${wy}:eof_action=endall[v0]"

# the captions: each pill fades in and out on one small transparent track
capw=2200
caph=140
graph="$graph;color=black@0:s=${capw}x${caph}:r=60:d=$dur,format=yuva420p[k0]"
n=0
i=3
last=k0
while IFS=' ' read -r s e text; do
    [ -f "$dir/cap_$n.png" ] || { n=$((n + 1)); continue; }
    d=$(echo "$e - $s" | bc -l)
    fo=$(echo "$d - 0.3" | bc -l)
    inputs="$inputs -loop 1 -framerate 60 -t $d -i $dir/cap_$n.png"
    graph="$graph;[$i:v]format=yuva420p,fade=in:st=0:d=0.25:alpha=1,fade=out:st=$fo:d=0.3:alpha=1,setpts=PTS-STARTPTS+$s/TB[c$n];[$last][c$n]overlay=(W-w)/2:(H-h)/2:eof_action=pass[k$i]"
    last=k$i
    i=$((i + 1))
    n=$((n + 1))
done < "$dir/captions.txt"
graph="$graph;[v0][$last]overlay=(W-w)/2:$((wy + ph + (ch - wy - ph - caph) / 2)),format=yuv420p[out]"

# shellcheck disable=SC2086
ffmpeg -v error -stats -y "$@" $inputs -filter_complex "$graph" -map "[out]" -t "$dur" \
    -c:v libx264 -preset medium -crf 17 -tune animation -threads 0 -movflags +faststart "$out"
echo "demo: $out ($dur s)"
