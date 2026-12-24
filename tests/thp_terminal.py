#!/usr/bin/env python3
"""thp_terminal.py <toe> <thp-check> <hand> -- hand as a THP terminal, held to the spec
(external/toe/docs/THP.md §12.3) by code that shares nothing with it.

Two ways round, each with a scratch keeper in a runtime folder of its own:

1. the keeper's relay is the terminal: it reaches `thp-check --terminal` as it would
   any machine's host, and toe's Python terminal (tools/thp_term.py) shows the tab
   through it -- the hello, the attach, sizes, acks, the reconnect with `have`, and a
   tab taken away are the relay's;
2. the keeper is the host of that Python terminal: a shell, a detach, a second
   terminal, a cut link, the resume.
"""
import os
import shutil
import subprocess
import sys
import tempfile

TOE, CHECK, HAND = sys.argv[1:4]
sys.path.insert(0, os.path.join(TOE, "tests"))
import thp_term_test as T  # noqa: E402

T.TERM_PY, T.CHECK = os.path.join(TOE, "tools", "thp_term.py"), CHECK
scratch = tempfile.mkdtemp()
os.chmod(scratch, 0o700)
os.environ.update(XDG_RUNTIME_DIR=scratch, HOME=scratch, HAND_KEEP_DISK="0")
T.SCRATCH = scratch


def status():
    return subprocess.run([HAND, "keep", "--status"], capture_output=True, text=True, timeout=20).stdout


try:
    report = os.path.join(scratch, "relay.txt")
    reach = subprocess.run([HAND, "keep", "--reach", "checker", "--", CHECK, "--terminal", "--trace", "--report", report],
                           capture_output=True, text=True, timeout=60)
    tabs = [l.split()[0] for l in status().split("\n") if "thp-check" in l and l.split()[0].isdigit()]
    T.ok(reach.returncode == 0 and len(tabs) == 1, "the keeper reaches `thp-check --terminal` as a place, and lists its tab", reach.stdout + reach.stderr)
    if tabs:
        _, _, text = T.checked(T.TERM_PY, report, host=[HAND, "keep", "--stdio"], pre=("--tab", tabs[0]))
        T.ok(text.rstrip().split("\n")[-1].startswith("PASS") and "FAIL" not in text, "...and the checker's verdict on hand's relay is PASS", text)
        print("".join("    | " + l + "\n" for l in text.rstrip().split("\n")), end="")
        if T.bad and os.path.exists(report + ".trace"):
            print(open(report + ".trace").read()[-3000:])
    subprocess.run([HAND, "keep", "--leave", "checker"], capture_output=True, timeout=20)
    T.with_host([HAND, "keep", "--stdio"])
finally:
    # the scratch keeper (this run's XDG_RUNTIME_DIR: never the user's own)
    for l in status().split("\n"):
        if l.startswith("keeper  pid "):
            try:
                os.kill(int(l.split()[2]), 15)
            except (OSError, ValueError):
                pass
    shutil.rmtree(scratch, ignore_errors=True)
print("PASS" if T.bad == 0 else "FAIL: %d" % T.bad)
sys.exit(1 if T.bad else 0)
