#!/usr/bin/env python3
"""Capture exactly what a program writes to its terminal, headless, for replay.

Runs COMMAND on a private pty at COLSxROWS, answers the queries a real
terminal would (DA1/DA2, XTVERSION, CPR, kitty keyboard, OSC 10/11, DECRQM --
passive mouse tracking 2029 included, as hand answers it), waits SECONDS and
saves every byte to OUT. Then replay it through the whole app, every frame
checked:

    tools/capture.py out.bin 100x30 6 -- zero new cap /bin/sh -c 'seq 200; sleep 2'
    HAND_REPLAY_GRID=100x30 HAND_REPLAY_CHUNK=64 build/hand --replay out.bin

zero: give it a private ZERO_SOCKET (so your own zero is never touched) and
leave ZERO_WINDOW unset (else it refuses to nest) -- this script does both.
"""
import os, pty, re, select, shutil, signal, struct, sys, tempfile, time
import fcntl, termios

if len(sys.argv) < 5 or "--" not in sys.argv:
    sys.exit(__doc__)
sep = sys.argv.index("--")
opts = sys.argv[1:sep]
keys = []   # --keys '1.5:\x1b,3:hello' : at 1.5 s send ESC, at 3 s type hello
if "--keys" in opts:
    i = opts.index("--keys")
    for item in opts[i + 1].split(","):
        t, _, text = item.partition(":")
        keys.append((float(t), text.encode().decode("unicode_escape").encode("latin1")))
    del opts[i:i + 2]
out_path, grid, secs = opts[0], opts[1], float(opts[2])
cmd = sys.argv[sep + 1:]
cols, rows = (int(x) for x in grid.split("x"))

sock = tempfile.mkdtemp(prefix="hand-cap")
env = dict(os.environ)
env.update(ZERO_SOCKET=sock + "/sock", TERM="xterm-256color", COLORTERM="truecolor", TERM_PROGRAM="hand")
for k in ("TMUX", "ZERO_WINDOW", "ZERO_TAB", "KITTY_WINDOW_ID", "WEZTERM_PANE"):
    env.pop(k, None)

pid, fd = pty.fork()
if pid == 0:
    os.execvpe(cmd[0], cmd, env)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

QUERY = re.compile(r"\x1b\[(?:0?c|>0?c|6n|>0?q|\?u|\?(\d+)\$p)|\x1b\](1[01]);\?(?:\x07|\x1b\\)")
SUPPORTED = {"1006": 2, "2029": 2, "2026": 2, "2004": 2, "1004": 2}

def answer(chunk):
    r = b""
    for m in QUERY.finditer(chunk.decode("latin1")):
        g = m.group(0)
        if g in ("\x1b[c", "\x1b[0c"): r += b"\x1b[?62;22c"
        elif g in ("\x1b[>c", "\x1b[>0c"): r += b"\x1b[>1;10;0c"
        elif g == "\x1b[6n": r += b"\x1b[%d;1R" % rows
        elif g.endswith("q"): r += b"\x1bP>|hand\x1b\\"
        elif g == "\x1b[?u": r += b"\x1b[?0u"
        elif m.group(2) == "10": r += b"\x1b]10;rgb:cdcd/d6d6/f4f4\x1b\\"
        elif m.group(2) == "11": r += b"\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\"
        elif m.group(1): r += b"\x1b[?%s;%d$y" % (m.group(1).encode(), SUPPORTED.get(m.group(1), 0))
    return r

out = bytearray()
start = time.time()
end = start + secs
while time.time() < end:
    while keys and time.time() - start >= keys[0][0]:
        os.write(fd, keys.pop(0)[1])
    ready, _, _ = select.select([fd], [], [], 0.05)
    if not ready: continue
    try: b = os.read(fd, 65536)
    except OSError: break
    if not b: break
    out.extend(b)
    if (a := answer(b)): os.write(fd, a)

open(out_path, "wb").write(bytes(out))
print(f"captured {len(out)} bytes to {out_path}")
try: os.kill(pid, signal.SIGKILL)
except ProcessLookupError: pass
# a zero server started on the private socket: stop it (only that one)
for p in os.listdir("/proc"):
    if not p.isdigit(): continue
    try:
        if ("ZERO_SOCKET=" + sock).encode() in open(f"/proc/{p}/environ", "rb").read():
            os.kill(int(p), signal.SIGKILL)
    except (OSError, PermissionError): pass
shutil.rmtree(sock, ignore_errors=True)
