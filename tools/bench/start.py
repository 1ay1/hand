#!/usr/bin/env python3
"""tools/bench/start.py -- how fast each terminal opens, and what it costs to
keep open, in the isolated headless sway of tools/nest/session.sh.

    tools/bench/start.py [TERMINAL...]        (RUNS=7, HAND=build-rel/hand)

Per terminal, after one warm-up launch (fonts and libraries in the page
cache, as on a desktop): RUNS launches, each timed from exec to
  * window -- sway maps its window (its first frame is on the output);
  * shell  -- the program it runs has started (it can take your keys).
Then, with the window open and idle for 2 s:
  * memory -- PSS of the terminal's processes (its helpers included, the
    program it runs not), MiB;
  * idle   -- CPU it burns doing nothing for 3 s (a blinking cursor), ms/s.
Each terminal runs with the same font and no user config.
"""
import json, os, statistics, subprocess, sys, threading, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RUNS = int(os.environ.get("RUNS", "7"))
HAND = os.environ.get("HAND", os.path.join(ROOT, "build-rel", "hand"))
FONT = "DejaVu Sans Mono"
OUT = "/tmp/hand-start"
os.makedirs(OUT, exist_ok=True)

env_line = subprocess.run(["sh", os.path.join(ROOT, "tools/nest/session.sh")], capture_output=True, text=True, timeout=20).stdout.strip().splitlines()[-1]
ENV = dict(os.environ)
for kv in env_line.split():
    k, v = kv.split("=", 1)
    ENV[k] = v
ENV.pop("DISPLAY", None)
subprocess.run(["swaymsg", "-q", "xwayland enable"], env=ENV, timeout=5)

cfg = os.path.join(OUT, "config")
os.makedirs(os.path.join(cfg, "hand"), exist_ok=True)
with open(os.path.join(cfg, "hand", "hand.vibe"), "w") as f:
    f.write(f'font {{\n  family "{FONT}"\n  size 16.0\n}}\n' + os.environ.get("HAND_VIBE_EXTRA", "").replace("\\n", "\n"))


def launch(t, ready):
    prog = ["sh", "-c", f"date +%s%N > {ready}; exec sleep 600"]
    return {
        "hand": ["env", f"XDG_CONFIG_HOME={cfg}", "HAND_KEEP=0", HAND, "-e", f"sh -c 'date +%s%N > {ready}; exec sleep 600'"],
        "alacritty": ["alacritty", "--config-file", "/dev/null", "-o", f'font.normal.family="{FONT}"', "-o", "font.size=12", "-e", *prog],
        "kitty": ["kitty", "--config", "NONE", "-o", f"font_family={FONT}", "-o", "font_size=12", *prog],
        "ghostty": ["ghostty", "--config-default-files=false", f"--font-family={FONT}", "--font-size=12", "-e", *prog],
        "wezterm": ["wezterm", "-n", "--config", f'font=wezterm.font("{FONT}")', "--config", "font_size=12", "start", "--always-new-process", "--", *prog],
        "foot": ["foot", "-c", "/dev/null", "-f", f"{FONT}:size=12", *prog],
        "st": ["st", "-f", f"{FONT}:size=12", "-e", *prog],
        "konsole": ["konsole", "--separate", "--nofork", "-p", f"Font={FONT},12", "-e", *prog],
        "xterm": ["xterm", "-fa", FONT, "-fs", "12", "-e", *prog],
    }.get(t)


def tree(pid):
    kids = {}
    for p in os.listdir("/proc"):
        if not p.isdigit():
            continue
        try:
            with open(f"/proc/{p}/stat") as f:
                s = f.read()
            ppid = int(s[s.rindex(")") + 2:].split()[1])
            kids.setdefault(ppid, []).append(int(p))
        except OSError:
            pass
    out, todo = [], [pid]
    while todo:
        p = todo.pop()
        out.append(p)
        todo += kids.get(p, [])
    return out


def comm(p):
    try:
        with open(f"/proc/{p}/comm") as f:
            return f.read().strip()
    except OSError:
        return ""


def terminal_pids(pid):   # the terminal and its helpers, not the program inside (sh/sleep)
    return [p for p in tree(pid) if comm(p) not in ("sh", "sleep")]


def pss_mib(pids):
    total = 0
    for p in pids:
        try:
            with open(f"/proc/{p}/smaps_rollup") as f:
                for line in f:
                    if line.startswith("Pss:"):
                        total += int(line.split()[1])
        except OSError:
            pass
    return total / 1024.0


def cpu_ms(pids):   # every thread's time on a CPU, ns-exact (stat's ticks are 10 ms)
    total = 0
    for p in pids:
        try:
            for th in os.listdir(f"/proc/{p}/task"):
                with open(f"/proc/{p}/task/{th}/schedstat") as f:
                    total += int(f.read().split()[0])
        except OSError:
            pass
    return total / 1e6


def windows():
    tree_ = json.loads(subprocess.run(["swaymsg", "-t", "get_tree", "-r"], env=ENV, capture_output=True, text=True, timeout=5).stdout)
    found = []
    def walk(n):
        if n.get("pid") and n.get("type") in ("con", "floating_con") and not n.get("nodes"):
            found.append(n)
        for c in n.get("nodes", []) + n.get("floating_nodes", []):
            walk(c)
    walk(tree_)
    return found


def close_all(proc):
    subprocess.run(["swaymsg", "-q", '[app_id=".*"] kill; [class=".*"] kill'], env=ENV, timeout=5, capture_output=True)
    for p in tree(proc.pid):
        try:
            os.kill(p, 15)
        except OSError:
            pass
    end = time.monotonic() + 5
    while time.monotonic() < end and (windows() or proc.poll() is None):
        time.sleep(0.05)
    if proc.poll() is None:
        proc.kill()
    for p in os.listdir("/proc"):   # a keeper hand started in the nest (never one of the user's)
        if p.isdigit() and comm(int(p)) == "hand":
            try:
                with open(f"/proc/{p}/environ", "rb") as f:
                    if b"XDG_RUNTIME_DIR=/tmp/hand-nest/run\0" in f.read():
                        os.kill(int(p), 15)
            except OSError:
                pass


def one(t, measure):
    ready = os.path.join(OUT, f"{t}.ready")
    if os.path.exists(ready):
        os.unlink(ready)
    sub = subprocess.Popen(["swaymsg", "-t", "subscribe", "-m", "-r", '["window"]'], env=ENV, stdout=subprocess.PIPE, text=True)
    time.sleep(0.2)   # subscribed before the launch
    seen = []
    def watch():
        for line in sub.stdout:
            try:
                ev = json.loads(line)
            except ValueError:
                continue
            if ev.get("change") == "new":
                seen.append(time.time_ns())
    th = threading.Thread(target=watch, daemon=True)
    th.start()
    t0 = time.time_ns()
    proc = subprocess.Popen(launch(t, ready), env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    end = time.monotonic() + 20
    while time.monotonic() < end and (not seen or not os.path.exists(ready) or os.path.getsize(ready) == 0):
        time.sleep(0.002)
    shown = (seen[0] - t0) / 1e6 if seen else None
    sub.kill()
    sh = None
    if os.path.exists(ready):
        with open(ready) as f:
            txt = f.read().strip()
        if txt:
            sh = (int(txt) - t0) / 1e6
    res = {"window": shown, "shell": sh}
    if measure:
        time.sleep(2.0)
        pids = terminal_pids(proc.pid)
        res["memory"] = pss_mib(pids)
        names = sorted({comm(p) for p in pids})
        res["procs"] = ",".join(names)
        c0 = cpu_ms(pids)
        time.sleep(3.0)
        res["idle"] = (cpu_ms(pids) - c0) / 3.0
    close_all(proc)
    return res


def med(xs):
    xs = [x for x in xs if x is not None]
    return statistics.median(xs) if xs else None


terms = sys.argv[1:] or ["hand", "foot", "alacritty", "kitty", "ghostty", "wezterm", "st", "konsole", "xterm"]
rows = []
print(f"load average {os.getloadavg()[0]:.1f} on {os.cpu_count()} CPUs (startup times mean little above ~2)", flush=True)
try:
    for t in terms:
        if t != "hand" and subprocess.run(["sh", "-c", f"command -v {t}"], capture_output=True).returncode != 0:
            continue
        one(t, False)   # warm-up
        runs = [one(t, i == 0) for i in range(RUNS)]
        r = {"term": t, "window": med([x["window"] for x in runs]), "shell": med([x["shell"] for x in runs]),
             "memory": runs[0].get("memory"), "idle": runs[0].get("idle"), "procs": runs[0].get("procs")}
        rows.append(r)
        fmt = lambda v, f: "—" if v is None else f % v
        print(f"{t:10} window {fmt(r['window'], '%6.0f')} ms  shell {fmt(r['shell'], '%6.0f')} ms  "
              f"memory {fmt(r['memory'], '%6.1f')} MiB  idle {fmt(r['idle'], '%5.1f')} ms/s  [{r['procs']}]", flush=True)
finally:
    with open(os.path.join("/tmp/hand-nest", "sway.pid")) as f:
        try:
            os.kill(int(f.read()), 15)
        except OSError:
            pass
with open(os.path.join(OUT, "results.json"), "w") as f:
    json.dump(rows, f, indent=1)
