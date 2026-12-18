#!/bin/sh
# tools/release_icons.sh -- hand's icons for every OS, cut from res/hand.svg (tools/logo.py):
#   res/macos/hand.icns   res/windows/hand.ico   res/linux/hand.png (512)
# Needs rsvg-convert, ImageMagick (magick) and python3; runs anywhere.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$root/res/macos" "$root/res/linux" "$root/res/windows"
for s in 16 24 32 48 64 128 256 512 1024; do
    rsvg-convert -w $s -h $s "$root/res/hand.svg" -o "$tmp/$s.png"
done
python3 "$root/tools/icns.py" "$root/res/macos/hand.icns" "$tmp"
cp "$tmp/512.png" "$root/res/linux/hand.png"
magick "$tmp/16.png" "$tmp/24.png" "$tmp/32.png" "$tmp/48.png" "$tmp/64.png" "$tmp/128.png" "$tmp/256.png" \
    "$root/res/windows/hand.ico"
ls -l "$root/res/macos/hand.icns" "$root/res/windows/hand.ico" "$root/res/linux/hand.png"
