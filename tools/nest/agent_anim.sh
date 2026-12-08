#!/bin/sh
# An agent that never stops animating (as agentty does while it streams),
# inline, under zero: lots of history first, then a live region redrawn every
# ~16 ms in synchronized frames, a finished line committed every third frame.
# History lines carry barcodes (tools/nest/readlines.py reads them off screen).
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
printf '\n\n\n\n\n\n'
exec python3 -c '
import sys, time
spin = "\u280b\u2819\u2839\u2838\u283c\u2834\u2826\u2827"
w = sys.stdout.buffer.write
k = 0
while True:
    s = "\x1b[?2026h"
    # the answer streams: a finished line commits above the live region (it
    # scrolls up into history), then the live region is redrawn below it
    s += "\x1b[5A\r\x1b[2K  \u25b8 answer line %d %s\r\n" % (k, "=" * (k % 60))
    s += "\r\n" * 5 + "\x1b[5A\r"
    for j in range(5):
        s += "\x1b[2K\x1b[38;5;%dm\u2502 %s Streaming %d \u2581\u2583\u2585\u2587\u2588\u2586\u2584\u2582 %s\x1b[0m\r\n" % (100 + (k + j) % 100, spin[(k + j) % 8], k, "x" * 50)
    s += "\x1b[?2026l"
    w(s.encode()); sys.stdout.flush()
    k += 1
    time.sleep(0.016)
'
