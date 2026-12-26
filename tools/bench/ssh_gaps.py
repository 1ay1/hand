#!/usr/bin/env python3
"""tools/bench/ssh_gaps.py -- what the network alone does to a far tab: no
hand at either end.

    tools/bench/ssh_gaps.py HOST [none|two|one] [SECONDS]

A program on HOST writes a frame number 60 times a second down an ssh; this
says how far apart they arrive here.

    none  nothing else on the link
    two   a second ssh floods beside it: a TCP connection of its own
    one   the flood shares the connection (ssh -M): ONE TCP stream, which is
          what a place's link is -- every tab of a machine comes through it

On one stream a lost packet holds everything behind it until it is sent
again, whoever it belonged to; on two, only the flood waits. What `one` shows
is the floor for hand's own numbers on that link (suite ssh live,
HAND_LIVE_SSH=HOST): the keepers bound what is on its way, they cannot make a
stream deliver around a hole.
"""
import os, select, shlex, subprocess, sys, tempfile, time

if len(sys.argv) < 2:
    sys.exit(__doc__)
host = sys.argv[1]
mode = sys.argv[2] if len(sys.argv) > 2 else "one"
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 4.0
tick = ("import sys,time\nt=time.monotonic()\nfor i in range(1000000):\n sys.stdout.write('%06d\\r'%i); sys.stdout.flush()\n"
        " t+=1/60; time.sleep(max(0,t-time.monotonic()))\n")
base = ["ssh", "-T", "-o", "BatchMode=yes"]
ctl, master, folder = [], None, None
if mode == "one":
    folder = tempfile.mkdtemp(prefix="ssh-gaps-")
    path = os.path.join(folder, "ctl")
    ctl = ["-o", "ControlPath=" + path]
    master = subprocess.Popen(base + ["-M", "-N"] + ctl + [host])
    for _ in range(200):
        if os.path.exists(path):
            break
        time.sleep(0.05)
t = subprocess.Popen(base + ctl + [host, "python3 -u -c " + shlex.quote(tick)], stdout=subprocess.PIPE, bufsize=0)
os.set_blocking(t.stdout.fileno(), False)
flood, flooded = None, 0


def listen(secs):
    """The gaps between arrivals over `secs`, the flood read meanwhile."""
    global flooded
    gaps, last, t0 = [], None, time.monotonic()
    while time.monotonic() - t0 < secs:
        fds = [t.stdout] + ([flood.stdout] if flood else [])
        ready, _, _ = select.select(fds, [], [], 0.02)
        if flood and flood.stdout in ready:
            try:
                flooded += len(os.read(flood.stdout.fileno(), 1 << 20))
            except BlockingIOError:
                pass
        if t.stdout in ready:
            try:
                got = os.read(t.stdout.fileno(), 65536)
            except BlockingIOError:
                got = b""
            if got:
                now = time.monotonic()
                if last is not None:
                    gaps.append(((now - last) * 1e3, now - t0))
                last = now
    return gaps


try:
    listen(1.0)   # python starting there
    if mode != "none":
        flood = subprocess.Popen(base + ctl + [host, "yes \"$(printf '%0180d' 7)\""], stdout=subprocess.PIPE, bufsize=0)
        os.set_blocking(flood.stdout.fileno(), False)
        listen(0.5)
    before = flooded
    gaps = listen(secs)
    ms = sorted(g for g, _ in gaps) or [0.0]
    late = [(g, at) for g, at in gaps if g > 34.0]
    print("%s: %d arrivals; gap median %.1f, p99 %.1f, worst %.1f ms; over two frames: %d%s; the flood %.1f MB/s" % (
        mode, len(gaps) + 1, ms[len(ms) // 2], ms[min(len(ms) - 1, len(ms) * 99 // 100)], ms[-1], len(late),
        "".join(" %dms@%.2fs" % (g, at) for g, at in late[:8]), (flooded - before) / secs / 1e6))
finally:
    for p in (t, flood, master):
        if p:
            p.kill()
            p.wait()
    if folder:
        try:
            os.unlink(os.path.join(folder, "ctl"))
        except OSError:
            pass
        os.rmdir(folder)
