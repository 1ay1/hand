#!/usr/bin/env python3
"""tools/bench/mac.py -- what hand costs on macOS: CPU, instructions, wakeups
and memory in a real window. (tools/bench/start.py is the Linux one.)

    tools/bench/mac.py BINARY [BINARY...]        (RUNS=3, SECONDS=2.5, CONFIG=a hand.vibe to run with,
                                                  EACH=1 to print every run)

Give two builds to compare them; their runs alternate, so a busy machine
weighs on both alike. Per run a window opens for a few seconds, with its own
config, runtime directory and no tab keeper (never the user's hand):

  * idle   -- a screen of text and a blinking cursor;
  * rest   -- the same, measured from 14 s on: the blink has come to rest;
  * tick   -- the same, one cell changing 60 times a second (a spinner);
  * scroll -- a line of output 60 times a second, the whole screen moving.

Columns: `shell`, ms from exec to the program inside starting; `cpu`, ms of
CPU a second, every thread; `Minstr`, millions of instructions a second (the
steadiest number of the lot: hardly moved by what else runs); `frames` drawn a
second, and `each`, millions of instructions per frame drawn -- two builds that
drew at different rates (a busy machine, a covered window) are only to be
compared by that; `wakeups` a
second; `memory`, the footprint Activity Monitor shows, MiB; `gpu`, the power
the whole GPU draws, mW. That one is the machine's, not hand's alone, and it
is there because most of a window's cost is not in its own process: the
WindowServer puts every frame together, blur included. It means something
only while nothing else on the screen moves.

The window must stay visible: a covered one draws nothing.
"""
import ctypes, os, re, shutil, signal, statistics, subprocess, sys, tempfile, threading, time

RUNS = int(os.environ.get("RUNS", "3"))
SECONDS = float(os.environ.get("SECONDS", "2.5"))
LOADS = os.environ.get("LOADS", "idle tick scroll").split()

libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib", use_errno=True)


class RusageV4(ctypes.Structure):   # struct rusage_info_v4, <sys/resource.h>
    _fields_ = [("uuid", ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in (
        "user_time system_time pkg_idle_wkups interrupt_wkups pageins wired resident footprint start exit "
        "c_user c_system c_pkg c_intr c_pageins c_elapsed read written "
        "q_default q_maintenance q_background q_utility q_legacy q_initiated q_interactive "
        "billed_system serviced_system logical_writes max_footprint instructions cycles "
        "billed_energy serviced_energy interval_max_footprint runnable").split()]


class Timebase(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


tb = Timebase()
libc.mach_timebase_info(ctypes.byref(tb))


class GpuEnergy:
    """Joules the GPU has used, from IOReport (what powermetrics reads, but
    without root). A private library: no reading, no column."""

    def __init__(self):
        self.sub = None
        try:
            self.cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
            self.io = ctypes.CDLL("/usr/lib/libIOReport.dylib")
            P, I64 = ctypes.c_void_p, ctypes.c_int64
            for lib, name, res, args in (
                    (self.cf, "CFStringCreateWithCString", P, [P, ctypes.c_char_p, ctypes.c_uint32]),
                    (self.cf, "CFStringGetCString", ctypes.c_bool, [P, ctypes.c_char_p, ctypes.c_long, ctypes.c_uint32]),
                    (self.cf, "CFDictionaryGetValue", P, [P, P]), (self.cf, "CFArrayGetCount", ctypes.c_long, [P]),
                    (self.cf, "CFArrayGetValueAtIndex", P, [P, ctypes.c_long]), (self.cf, "CFRelease", None, [P]),
                    (self.io, "IOReportCopyChannelsInGroup", P, [P, P, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64]),
                    (self.io, "IOReportCreateSubscription", P, [P, P, P, ctypes.c_uint64, P]),
                    (self.io, "IOReportCreateSamples", P, [P, P, P]), (self.io, "IOReportChannelGetChannelName", P, [P]),
                    (self.io, "IOReportChannelGetUnitLabel", P, [P]), (self.io, "IOReportSimpleGetIntegerValue", I64, [P, ctypes.c_int32])):
                f = getattr(lib, name)
                f.restype, f.argtypes = res, args
            channels = self.io.IOReportCopyChannelsInGroup(self.string("Energy Model"), None, 0, 0, 0)
            self.wanted = P()
            self.sub = self.io.IOReportCreateSubscription(None, channels, ctypes.byref(self.wanted), 0, None) if channels else None
        except (OSError, AttributeError):
            pass

    def string(self, s):
        return self.cf.CFStringCreateWithCString(None, s.encode(), 0x08000100)

    def text(self, ref):
        buf = ctypes.create_string_buffer(128)
        return buf.value.decode().strip() if ref and self.cf.CFStringGetCString(ref, buf, 128, 0x08000100) else ""

    def joules(self):
        sample = self.io.IOReportCreateSamples(self.sub, self.wanted, None) if self.sub else None
        if not sample:
            return None
        found = None
        channels = self.cf.CFDictionaryGetValue(sample, self.string("IOReportChannels"))
        for i in range(self.cf.CFArrayGetCount(channels) if channels else 0):
            c = self.cf.CFArrayGetValueAtIndex(channels, i)
            if self.text(self.io.IOReportChannelGetChannelName(c)) == "GPU Energy":
                unit = {"mJ": 1e-3, "uJ": 1e-6, "nJ": 1e-9}.get(self.text(self.io.IOReportChannelGetUnitLabel(c)))
                if unit:
                    found = self.io.IOReportSimpleGetIntegerValue(c, 0) * unit
        self.cf.CFRelease(sample)
        return found


gpu = GpuEnergy()


def usage(pid):
    r = RusageV4()
    if libc.proc_pid_rusage(pid, 4, ctypes.byref(r)) != 0:
        raise OSError(ctypes.get_errno(), "proc_pid_rusage")
    return r


PROGRAM = r'''
import sys, time
ready, load = sys.argv[1], sys.argv[2]
open(ready, "w").write(str(time.time_ns()))
w = sys.stdout.write
words = "the quick brown fox jumps over the lazy dog and keeps going until the line is full of words ".split()
def line(i):
    return "".join(f"\x1b[{31 + (i + k) % 7}m{x} " for k, x in enumerate((words * 3)[:24])) + "\x1b[0m"
w("\x1b[?7l" + "\r\n".join(line(i) for i in range(80)) + "\r\n")
sys.stdout.flush()
i = 0
t = time.monotonic()
while True:
    if load in ("idle", "rest"):
        time.sleep(60)
        continue
    i += 1
    t += 1 / 60
    time.sleep(max(0, t - time.monotonic()))
    w("\r" + "|/-\\"[i % 4] if load == "tick" else line(i) + "\r\n")
    sys.stdout.flush()
'''


def frame_rate(reports, start):
    """Frames a second from mayag's once-a-second counts, [(when, frames)]:
    each count covers the time since the one before it."""
    r = [x for x in reports if x[0] >= start - 1.2]
    return sum(n for _, n in r[1:]) / (r[-1][0] - r[0][0]) if len(r) > 1 else 0.0


def one(binary, load, tmp):
    ready = os.path.join(tmp, "ready")
    if os.path.exists(ready):
        os.unlink(ready)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HAND_", "MAYAG_"))}
    env.update(HAND_CONFIG=os.path.join(tmp, "hand.vibe"), HAND_KEEP="0", XDG_RUNTIME_DIR=tmp, MAYAG_FRAMESTATS="1")
    t0 = time.time_ns()
    p = subprocess.Popen([binary, "-e", f"/usr/bin/python3 {tmp}/program.py {ready} {load}"], env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, errors="replace")
    reports = []

    def listen():
        for text in p.stderr:
            if m := re.search(r"mayag: (\d+) frames ", text):
                reports.append((time.monotonic(), int(m[1])))
    threading.Thread(target=listen, daemon=True).start()
    try:
        end = time.monotonic() + 10
        while time.monotonic() < end and not (os.path.exists(ready) and os.path.getsize(ready)):
            if p.poll() is not None:
                raise RuntimeError(f"{binary} left with {p.returncode}")
            time.sleep(0.002)
        with open(ready) as f:
            shell = (int(f.read()) - t0) / 1e6
        # opened, fonts read, the first screen drawn, the entrance over
        time.sleep(14 if load == "rest" else 2.0)
        a, ja, ta = usage(p.pid), gpu.joules(), time.monotonic()
        time.sleep(SECONDS)
        b, jb, dt = usage(p.pid), gpu.joules(), time.monotonic() - ta
    finally:
        p.send_signal(signal.SIGTERM)
        try:
            p.wait(3)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
    ms = tb.numer / tb.denom / 1e6
    minstr = (b.instructions - a.instructions) / 1e6 / dt
    frames = frame_rate(list(reports), ta)
    return {
        "shell": shell,
        "cpu": (b.user_time + b.system_time - a.user_time - a.system_time) * ms / dt,
        "minstr": minstr,
        "frames": frames,
        "each": minstr / frames if frames >= 5 else float("nan"),
        "wakeups": (b.pkg_idle_wkups + b.interrupt_wkups - a.pkg_idle_wkups - a.interrupt_wkups) / dt,
        "memory": b.footprint / 1048576,
        "gpu": (jb - ja) * 1e3 / dt if ja is not None and jb is not None else float("nan"),
    }


def main():
    binaries = [os.path.abspath(b) for b in sys.argv[1:]]
    if not binaries:
        sys.exit(__doc__)
    print(f"load average {os.getloadavg()[0]:.1f} on {os.cpu_count()} CPUs; medians of {RUNS}", flush=True)
    with tempfile.TemporaryDirectory(prefix="hand-bench-", dir="/tmp") as tmp:
        with open(os.path.join(tmp, "program.py"), "w") as f:
            f.write(PROGRAM)
        if os.environ.get("CONFIG"):
            shutil.copy(os.environ["CONFIG"], os.path.join(tmp, "hand.vibe"))
        for b in binaries:
            one(b, "idle", tmp)   # warm-up: libraries and fonts in the page cache
        for load in LOADS:
            got = {b: [] for b in binaries}
            for _ in range(RUNS):
                for b in binaries:
                    got[b].append(one(b, load, tmp))
                    if os.environ.get("EACH"):   # every run, not the medians alone: is one of them odd?
                        r = got[b][-1]
                        print(f"  {load:7} {r['minstr']:7.1f} Minstr/s  frames {r['frames']:5.1f}/s  each {r['each']:5.2f}  "
                              f"cpu {r['cpu']:6.1f}  wakeups {r['wakeups']:4.0f}  {b}", flush=True)
            for b in binaries:
                m = {k: statistics.median(r[k] for r in got[b]) for k in got[b][0]}
                blank = sum(r["frames"] < 5 for r in got[b]) if load != "rest" else 0
                print(f"{load:7} shell {m['shell']:5.0f} ms  cpu {m['cpu']:6.1f} ms/s  {m['minstr']:7.1f} Minstr/s  "
                      f"frames {m['frames']:5.1f}/s  each {m['each']:5.2f} Minstr  "
                      f"wakeups {m['wakeups']:5.0f}/s  memory {m['memory']:5.0f} MiB  gpu {m['gpu']:5.0f} mW  {b}"
                      + (f"  ({blank} of {RUNS} runs drew nothing: covered, or no focus and so no blink)" if blank else ""), flush=True)


main()
