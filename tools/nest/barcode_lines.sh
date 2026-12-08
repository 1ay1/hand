#!/bin/sh
# History lines a screenshot can read (tools/nest/readlines.py): line i is a
# sync block, then i in 10 bits as two-cell blocks, then text; then a short
# live region, as an inline TUI draws. Used by tools/nest/zero_scroll.sh.
i=0
while [ $i -lt 600 ]; do
  s='█ '; b=512
  while [ $b -ge 1 ]; do
    if [ $(( (i / b) % 2 )) -eq 1 ]; then s="$s██"; else s="$s  "; fi
    b=$((b / 2))
  done
  printf '%s  line %d\n' "$s" "$i"
  i=$((i+1))
done
printf '\n\n\n\n'
k=0
while [ $k -lt 40 ]; do
  printf '\033[?2026h\033[4A\r\033[2Kcommitted %d\r\n\033[2K| live a %d\r\n\033[2K| live b %d\r\n\033[2K| live c %d\r\n\033[?2026l' "$k" "$k" "$k" "$k"
  sleep 0.05; k=$((k+1))
done
sleep 300
