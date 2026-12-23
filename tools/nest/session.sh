#!/bin/sh
# An isolated, headless Wayland session for real-window tests of hand: its own
# sway (no outputs or input devices of the user's), its own sockets. Prints the
# env to talk to it. Stop with: kill $(cat /tmp/hand-nest/sway.pid)
# Renderer: vulkan by default -- sway on the GPU, so hand gets dmabuf and runs
# its GPU path, as on a desktop (on pixman hand falls back to its software
# rasteriser, and timing it there measures the wrong renderer).
# HAND_KEEP_DISK=0: HOME is still the user's, and a keeper started in here must
# never leave its tabs for the user's next login.
# WLR_RENDERER=pixman when there is no GPU. Shots: `grim -t ppm`.
set -e
D=/tmp/hand-nest
rm -rf "$D"; mkdir -p "$D/run"; chmod 700 "$D/run"
cat > "$D/sway.conf" <<'EOF'
output HEADLESS-1 resolution 1600x1000 scale 1
default_border none
focus_follows_mouse no
seat seat0 hide_cursor 0
EOF
XDG_RUNTIME_DIR="$D/run" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=${WLR_RENDERER:-vulkan} \
  setsid sway -c "$D/sway.conf" </dev/null >"$D/sway.log" 2>&1 &
echo $! > "$D/sway.pid"
for i in $(seq 1 50); do
  sock=$(ls "$D/run" 2>/dev/null | grep -E '^wayland-[0-9]+$' | head -1)
  ipc=$(ls "$D/run" 2>/dev/null | grep -E '^sway-ipc' | head -1)
  [ -n "$sock" ] && [ -n "$ipc" ] && break
  sleep 0.1
done
[ -n "$sock" ] || { echo "sway did not start"; tail -5 "$D/sway.log"; exit 1; }
echo "XDG_RUNTIME_DIR=$D/run WAYLAND_DISPLAY=$sock SWAYSOCK=$D/run/$ipc HAND_KEEP_DISK=0"
