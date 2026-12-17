#!/bin/sh
# tools/release_icons.sh -- hand's icons for every OS, cut from tools/icon.swift:
#   res/macos/hand.icns   res/windows/hand.ico   res/linux/hand.png (512)
# Run on a Mac (swift, sips, iconutil, ffmpeg) after changing the icon.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
swift "$root/tools/icon.swift" "$tmp/1024.png" 1024
mkdir -p "$root/res/macos" "$root/res/linux" "$tmp/hand.iconset"
for s in 16 32 128 256 512; do
    sips -z $s $s "$tmp/1024.png" --out "$tmp/hand.iconset/icon_${s}x${s}.png" >/dev/null
    d=$((s * 2))
    sips -z $d $d "$tmp/1024.png" --out "$tmp/hand.iconset/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$tmp/hand.iconset" -o "$root/res/macos/hand.icns"
sips -z 512 512 "$tmp/1024.png" --out "$root/res/linux/hand.png" >/dev/null
sips -z 256 256 "$tmp/1024.png" --out "$tmp/256.png" >/dev/null
ffmpeg -v error -y -i "$tmp/256.png" "$root/res/windows/hand.ico"
rm -rf "$tmp"
ls -l "$root/res/macos/hand.icns" "$root/res/windows/hand.ico" "$root/res/linux/hand.png"
