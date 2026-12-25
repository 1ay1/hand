#!/usr/bin/env python3
"""tools/bench/frames.py -- what a frame costs in a real window on Linux:
hand on the GPU (Vulkan, Wayland) in the isolated headless sway of
tools/nest/session.sh, never the user's desktop. (tools/bench/mac.py is the
macOS one; `hand --bench` times the same pipeline without a window or a GPU.)

    tools/bench/frames.py WHAT [WHAT...]

WHAT is a hand binary (two to compare builds: their runs alternate, so a busy
machine weighs on both alike; `build/hand,KEY=VALUE` runs it with that in its
environment) or another terminal's name (foot, alacritty, kitty, ghostty,
wezterm), run with the same font.

    RUNS=3 SECONDS=3 SIZE=1600x1000 LOADS="idle tick type scroll flood"
    CONFIG=a hand.vibe to run hand with (default: the same font, the rest hand's defaults)
    THREADS=1 to print hand's CPU by thread, STAGES=1 its frame by stage

Per run a window fills the output and a program inside it makes the load:

  * idle   -- a screen of coloured text and a blinking cursor;
  * tick   -- the same, one cell changing 60 times a second (a spinner);
  * type   -- a character 60 times a second at the foot of the screen;
  * scroll -- a line of output 60 times a second, the whole screen moving;
  * flood  -- lines as fast as the program can write them;
  * bg     -- a program that owns the screen, every cell with a background
              colour of its own (an editor with a theme), one cell changing
              60 times a second;
  * tui    -- the same screen, every row of it redrawn 60 times a second.

bg and tui are not in the default LOADS: name them.

Columns: `cpu`, ms of CPU a second, every thread of the terminal (not the
program inside it); `Minstr`, millions of instructions a second (the steadiest
of the lot, hardly moved by what else runs; needs perf) and `Mcycles`, the
same of CPU cycles (what the instructions cost: memory they wait for counts,
the clock speed of the moment does not); `frames` drawn a
second and `each`, CPU ms per frame drawn (hand only: mayag counts its
frames); `wakeups` a second; `sway`, ms of CPU a second the compositor spent
putting those frames on the output; `memory`, PSS in MiB.
"""
import os, re, shutil, signal, statistics, subprocess, sys, threading, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RUNS = int(os.environ.get("RUNS", "3"))
SECONDS = float(os.environ.get("SECONDS", "3"))
SIZE = os.environ.get("SIZE", "1600x1000")
LOADS = os.environ.get("LOADS", "idle tick type scroll flood").split()
FONT = "DejaVu Sans Mono"
NEST = "/tmp/hand-nest"
OUT = "/tmp/hand-frames"

PROGRAM = r'''
import os, sys, time
ready, load = sys.argv[1], sys.argv[2]
w = sys.stdout.write
words = "the quick brown fox jumps over the lazy dog and keeps going until the line is full of words ".split()
cols, rows = os.get_terminal_size()
def line(i):
    return "".join(f"\x1b[{31 + (i + k) % 7}m{x} " for k, x in enumerate((words * 9)[:max(cols // 6, 4)])) + "\x1b[0m"
def filled(i):   # a row of words, each on a background of its own, to the right edge
    return "".join(f"\x1b[48;5;{17 + (i + k) % 6};{31 + (i + k) % 7}m{x} " for k, x in enumerate((words * 9)[:max(cols // 6, 4)])) + "\x1b[48;5;236m\x1b[K\x1b[0m"
if load in ("bg", "tui"):
    w("\x1b[?1049h\x1b[?7l\x1b[H" + "\r\n".join(filled(i) for i in range(rows)))
    sys.stdout.flush()
    open(ready, "w").write(str(time.time_ns()))
    i = 0
    t = time.monotonic()
    while True:
        i += 1
        t += 1 / 60
        time.sleep(max(0, t - time.monotonic()))
        w("\x1b[H" + "|/-\\"[i % 4] if load == "bg" else "\x1b[H" + "\r\n".join(filled(i + r) for r in range(rows)))
        sys.stdout.flush()
w("\x1b[?7l" + "\r\n".join(line(i) for i in range(rows * 3)) + "\r\n")
sys.stdout.flush()
open(ready, "w").write(str(time.time_ns()))
i = 0
t = time.monotonic()
while True:
    if load == "idle":
        time.sleep(60)
        continue
    i += 1
    if load == "flood":
        w("".join(line(i + k) + "\r\n" for k in range(64)))
        continue
    t += 1 / 60
    time.sleep(max(0, t - time.monotonic()))
    w({"tick": "\r" + "|/-\\"[i % 4], "type": "\r\x1b[K" if i % 100 == 0 else "abcdefghij"[i % 10]}.get(load) or line(i) + "\r\n")
    sys.stdout.flush()
'''


def comm(p):
    try:
        with open(f"/proc/{p}/comm") as f:
            return f.read().strip()
    except OSError:
        return ""


def tree(pid):
    kids = {}
    for p in os.listdir("/proc"):
        if p.isdigit():
            try:
                with open(f"/proc/{p}/stat") as f:
                    s = f.read()
                kids.setdefault(int(s[s.rindex(")") + 2:].split()[1]), []).append(int(p))
            except OSError:
                pass
    out, todo = [], [pid]
    while todo:
        p = todo.pop()
        out.append(p)
        todo += kids.get(p, [])
    return out


def terminal_pids(pid):   # the terminal and its helpers, not the program inside
    return [p for p in tree(pid) if comm(p) not in ("sh", "python3", "env")]


def threads(pids):
    """{(pid, tid): (name, cpu ns, wakeups)}: time on a CPU is ns-exact here (stat's ticks are 10 ms)."""
    got = {}
    for p in pids:
        try:
            for th in os.listdir(f"/proc/{p}/task"):
                with open(f"/proc/{p}/task/{th}/schedstat") as f:
                    ns = int(f.read().split()[0])
                with open(f"/proc/{p}/task/{th}/status") as f:
                    woke = sum(int(x.split()[1]) for x in f if x.startswith("voluntary_ctxt"))
                got[(p, th)] = (comm(f"{p}/task/{th}"), ns, woke)
        except OSError:
            pass
    return got


def pss_mib(pids):
    kb = 0
    for p in pids:
        try:
            with open(f"/proc/{p}/smaps_rollup") as f:
                kb += sum(int(x.split()[1]) for x in f if x.startswith("Pss:"))
        except OSError:
            pass
    return kb / 1024.0


def launch(what, cfg, command):
    if os.path.sep in what:
        binary, *extra = what.split(",")   # build/hand,MAYAG_GPU_DAMAGE=0: the same build, a switch thrown
        return ["env", f"HAND_CONFIG={cfg}/hand/hand.vibe", "HAND_KEEP=0", "MAYAG_FRAMESTATS=1", *extra, binary, "-e", command]
    prog = command.split()
    return {
        "foot": ["foot", "-c", "/dev/null", "-f", f"{FONT}:size=12", *prog],
        "alacritty": ["alacritty", "--config-file", "/dev/null", "-o", f'font.normal.family="{FONT}"', "-o", "font.size=12", "-e", *prog],
        "kitty": ["kitty", "--config", "NONE", "-o", f"font_family={FONT}", "-o", "font_size=12", *prog],
        "ghostty": ["ghostty", "--config-default-files=false", f"--font-family={FONT}", "--font-size=12", "-e", *prog],
        "wezterm": ["wezterm", "-n", "--config", f'font=wezterm.font("{FONT}")', "--config", "font_size=12", "start", "--always-new-process", "--", *prog],
    }[what]


def one(what, load, env, sway):
    ready = os.path.join(OUT, "ready")
    if os.path.exists(ready):
        os.unlink(ready)
    p = subprocess.Popen(launch(what, os.path.join(OUT, "config"), f"/usr/bin/python3 {OUT}/program.py {ready} {load}"), env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors="replace", start_new_session=True)
    frames, stages = [], []

    def listen():
        for text in p.stderr:
            if m := re.search(r"mayag: (\d+) frames +view ([\d.]+) +cascade ([\d.]+) +layout ([\d.]+) +paint ([\d.]+) +render ([\d.]+)", text):
                frames.append((time.monotonic(), int(m[1])))
                stages.append([float(m[k]) for k in range(2, 7)])
    threading.Thread(target=listen, daemon=True).start()
    try:
        end = time.monotonic() + 15
        while not (os.path.exists(ready) and os.path.getsize(ready)):
            if p.poll() is not None or time.monotonic() > end:
                raise RuntimeError(f"{what} did not start its program")
            time.sleep(0.005)
        time.sleep(2.0)   # opened, fonts read, the first screen drawn, the entrance over
        pids = terminal_pids(p.pid)
        stat = None
        if shutil.which("perf"):   # counts every thread there is and every one started meanwhile
            stat = subprocess.Popen(["perf", "stat", "-x,", "-e", "instructions:u,cycles:u", "-p", ",".join(map(str, pids))],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            time.sleep(0.1)
        a, sa, ta = threads(pids), threads([sway]), time.monotonic()
        time.sleep(SECONDS)
        b, sb, dt = threads(pids), threads([sway]), time.monotonic() - ta
        instr = cycles = float("nan")
        if stat:
            stat.send_signal(signal.SIGINT)
            counts = [x.split(",") for x in stat.communicate(timeout=5)[1].splitlines()]
            # one line per PMU (P and E cores); a PMU that counts no instructions is no CPU of its own, and its cycles are the other's again
            pmu = lambda c: c[2].split("/")[0] if "/" in c[2] else ""
            real = {pmu(c) for c in counts if len(c) > 2 and c[0].isdigit() and "instructions" in c[2]}
            total = lambda name: sum(int(c[0]) for c in counts if len(c) > 2 and c[0].isdigit() and name in c[2] and pmu(c) in real) / 1e6 / dt
            if any(c[0].isdigit() for c in counts):
                instr, cycles = total("instructions"), total("cycles")
        memory = pss_mib(pids)
    finally:
        for q in tree(p.pid)[::-1]:
            try:
                os.kill(q, signal.SIGTERM)
            except OSError:
                pass
        try:
            p.wait(3)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
    used = lambda x, y: sum(v[1] - x.get(k, ("", 0, 0))[1] for k, v in y.items()) / 1e6 / dt
    by_thread = {}
    for k, v in b.items():
        was = a.get(k, ("", 0, 0))
        name = v[0] + (" (main)" if k[1] == str(k[0]) else f" {k[1]}")
        cpu_, woke_ = by_thread.get(name, (0.0, 0.0))
        by_thread[name] = (cpu_ + (v[1] - was[1]) / 1e6 / dt, woke_ + (v[2] - was[2]) / dt)
    seen = [x for x in frames if x[0] >= ta - 1.2]   # each count covers the time since the one before it
    fps = sum(n for _, n in seen[1:]) / (seen[-1][0] - seen[0][0]) if len(seen) > 1 else float("nan")
    cpu = used(a, b)
    return {
        "cpu": cpu, "minstr": instr, "mcycles": cycles, "frames": fps, "each": cpu / fps if fps >= 5 else float("nan"),
        "wakeups": sum(v[2] - a.get(k, ("", 0, 0))[2] for k, v in b.items()) / dt,
        "sway": used(sa, sb), "memory": memory, "threads": by_thread,
        "stages": [statistics.mean(s[k] for s in stages[-3:]) for k in range(5)] if stages else None,
    }


def main():
    whats = [os.path.abspath(w.split(",")[0]) + "".join("," + x for x in w.split(",")[1:]) if os.path.sep in w or os.path.exists(w.split(",")[0]) else w for w in sys.argv[1:]]
    if not whats:
        sys.exit(__doc__)
    os.makedirs(os.path.join(OUT, "config", "hand"), exist_ok=True)
    with open(os.path.join(OUT, "program.py"), "w") as f:
        f.write(PROGRAM)
    vibe = os.path.join(OUT, "config", "hand", "hand.vibe")
    if os.environ.get("CONFIG"):
        shutil.copy(os.environ["CONFIG"], vibe)
    else:
        with open(vibe, "w") as f:
            f.write(f'font {{\n  family "{FONT}"\n  size 16.0\n}}\n')
    line = subprocess.run(["sh", os.path.join(ROOT, "tools/nest/session.sh")], capture_output=True, text=True, timeout=20).stdout.strip().splitlines()[-1]
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HAND_", "MAYAG_")) and k != "DISPLAY"}
    env.update(kv.split("=", 1) for kv in line.split())
    with open(os.path.join(NEST, "sway.pid")) as f:
        sway = int(f.read())
    try:
        w, h = SIZE.split("x")
        subprocess.run(["swaymsg", "-q", f"output HEADLESS-1 resolution {w}x{h}"], env=env, timeout=5)
        print(f"{SIZE}, load average {os.getloadavg()[0]:.1f} on {os.cpu_count()} CPUs; medians of {RUNS}", flush=True)
        for x in whats:
            one(x, "idle", env, sway)   # warm-up: libraries and fonts in the page cache
        for load in LOADS:
            got = {x: [] for x in whats}
            for _ in range(RUNS):
                for x in whats:
                    got[x].append(one(x, load, env, sway))
            for x in whats:
                m = {k: statistics.median(r[k] for r in got[x]) for k in ("cpu", "minstr", "mcycles", "frames", "each", "wakeups", "sway", "memory")}
                print(f"{load:6} cpu {m['cpu']:6.1f} ms/s  {m['minstr']:7.1f} Minstr/s  {m['mcycles']:7.1f} Mcycles/s  frames {m['frames']:5.1f}/s  each {m['each']:5.2f} ms  "
                      f"wakeups {m['wakeups']:5.0f}/s  sway {m['sway']:5.1f} ms/s  memory {m['memory']:5.0f} MiB  {x}", flush=True)
                mid = sorted(got[x], key=lambda r: r["cpu"])[len(got[x]) // 2]
                if os.environ.get("STAGES") and mid["stages"]:
                    print("       " + "  ".join(f"{n} {v:.3f}" for n, v in zip(("view", "cascade", "layout", "paint", "render"), mid["stages"])) + "  ms a frame", flush=True)
                if os.environ.get("THREADS"):
                    print("       " + "  ".join(f"{n} {v[0]:.1f} ms/s {v[1]:.0f} wakeups/s" for n, v in sorted(mid["threads"].items(), key=lambda kv: -kv[1][0]) if v[0] >= 0.05 or v[1] >= 1), flush=True)
    finally:
        try:
            os.kill(sway, signal.SIGTERM)
        except OSError:
            pass


main()
