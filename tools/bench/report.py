#!/usr/bin/env python3
"""tools/bench/report.py OUT_DIR TERMINAL... -- vs.sh's results as a table.

Each cell is the median time (ms) a terminal took to take one sample of that
vtebench benchmark (>= 1 MiB of its bytes); lower is faster. The fastest in
each row is bold, and the last rows count wins and give each terminal's
geometric mean relative to the fastest per benchmark (1.00 = always the
fastest)."""
import json
import math
import statistics
import sys
from pathlib import Path


def load(dat: Path) -> dict[str, list[float]]:
    lines = dat.read_text().splitlines()
    names = lines[0].split()
    cols: dict[str, list[float]] = {n: [] for n in names}
    for row in lines[1:]:
        for n, v in zip(names, row.split()):
            if v != "_":
                cols[n].append(float(v))
    return {n: v for n, v in cols.items() if v}


def main() -> None:
    out = Path(sys.argv[1])
    terms = [t for t in sys.argv[2:] if (out / f"{t}.dat").exists()]
    if not terms:
        print("no results")
        return
    data = {t: load(out / f"{t}.dat") for t in terms}
    benches = sorted({b for d in data.values() for b in d})
    med = {t: {b: statistics.median(v) for b, v in data[t].items()} for t in terms}
    grid = {t: (out / f"{t}.size").read_text().strip() if (out / f"{t}.size").exists() else "?" for t in terms}

    wins = {t: 0 for t in terms}
    ratios: dict[str, list[float]] = {t: [] for t in terms}
    rows = []
    for b in benches:
        have = {t: med[t][b] for t in terms if b in med[t]}
        best = min(have.values())
        winner = min(have, key=have.get)
        wins[winner] += 1
        cells = []
        for t in terms:
            if t not in have:
                cells.append("—")
                continue
            ratios[t].append(have[t] / best if best > 0 else 1.0)
            s = f"{have[t]:.0f}"
            cells.append(f"**{s}**" if t == winner else s)
        rows.append(f"| {b} | " + " | ".join(cells) + " |")

    print("| benchmark (ms, lower is faster) | " + " | ".join(terms) + " |")
    print("|---|" + "---:|" * len(terms))
    print("| grid (rows cols) | " + " | ".join(grid[t] for t in terms) + " |")
    for r in rows:
        print(r)
    print("| **wins** | " + " | ".join(str(wins[t]) for t in terms) + " |")
    gm = {t: math.exp(sum(map(math.log, ratios[t])) / len(ratios[t])) if ratios[t] else float("nan") for t in terms}
    print("| **× the fastest (geomean)** | " + " | ".join(f"{gm[t]:.2f}" for t in terms) + " |")
    (out / "summary.json").write_text(json.dumps({"median_ms": med, "grid": grid, "wins": wins, "geomean_vs_best": gm}, indent=1))


if __name__ == "__main__":
    main()
