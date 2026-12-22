#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Measure every number that the documentation quotes for one machine.

  bench/publish.py "Ryzen 9700X"       write bench/results/ryzen-9700x*.csv
  bench/publish.py NAME op=get         refresh only these workloads

Each map gets the fastest of its ways to use the worker budget. Every run
is a fresh process with fresh inputs, and rounds alternate between the
maps. A comparison stops once its middle three ratios agree within 5%, or
after seven rounds, and reports medians. This takes about ten minutes. Recorded keys in build/columns/*.u64 are counted too. Then run
bench/report.py to redraw the figures and tables.
"""

import csv
import itertools
import math
import random
import sys
import time
from statistics import median

import bench

BASE = {
    "keys": "wide",
    "value": "2",
    "order": "shuffle",
    "hit": "100",
    "member": "random",
    "hot": "0",
    "window": "4096",
    "reserve": "100",
    "frozen": "0",
}
SIZES = "1000,5000,25000,125000,600000,3000000,15000000"
TEAMS = "1,2,4,8,16,32,64,96"
# A panel varies the axes with several levels and holds the rest at BASE.
PANELS = [
    # From a table that fits in L1 to one far larger than L3.
    f"op=get entries={SIZES} workers=1,8 frozen=1 hit=5,50,95",
    f"op=add entries={SIZES} workers=1,8",
    f"op=group entries={SIZES} workers=1,8 hit=50,95",
    f"op=build entries={SIZES} workers=1,8 reserve=0,100",
    # One axis at a time.
    "op=get,add,erase entries=3000000 workers=1,8 hit=0,5,25,50,75,95,100",
    "op=set,mixed entries=3000000 workers=1,8",
    "op=get,add entries=25000,3000000 workers=1,8 window=1,16,256",
    "op=walk entries=25000,3000000 workers=1,8 frozen=1 window=1,4,16,64,256,4096",
    "op=add entries=25000,3000000 workers=1,8 hot=30,90",
    "op=build entries=3000000 workers=1,8 value=0,1,4,8",
    # More workers.
    f"op=get entries=15000000 workers={TEAMS} frozen=1 hit=50",
    f"op=build,add entries=15000000 workers={TEAMS}",
    f"op=group entries=15000000 workers={TEAMS} hit=95",
]
# Count recorded keys too, if there are any. Each file holds 64-bit integers.
for f in sorted((bench.ROOT / "build/columns").glob("*.u64")):
    PANELS.append(
        f"op=group workers=1,8 reserve=0 entries={f.stat().st_size // 8} keys={f}"
    )
AXES = ["op", "entries", "workers", *BASE]
FIELDS = ["ns", "cpu", "bytes", "peak"]


def cells(space):
    """Every workload in the panels that this machine and the request allow."""
    asked = {
        axis: levels for axis, levels in space.items() if levels != bench.SPACE[axis]
    }
    found = {}
    for panel in PANELS:
        axes = dict(word.split("=") for word in panel.split())
        for levels in itertools.product(*(v.split(",") for v in axes.values())):
            cell = BASE | dict(zip(axes, levels, strict=True)) | {"place": "near"}
            fits = int(cell["workers"]) <= sum(map(len, bench.CORES))
            if fits and all(cell[axis] in levels for axis, levels in asked.items()):
                found[tuple(cell[a] for a in AXES)] = cell
    return found


def middle(runs, field="ns"):
    return median(r[field] for r in runs)


def compare(cell, maps):
    """Everything known about one workload so far."""
    ways = {(m, i): way for m, v in maps.items() for i, way in enumerate(v.ways(cell))}
    return {"cell": cell, "ways": ways, "runs": {way: [] for way in ways}}


def best(item):
    """Each map's runs with the way that is fastest over all rounds."""
    order = sorted(item["runs"], key=lambda way: -middle(item["runs"][way]))
    return {m: (item["ways"][m, i], item["runs"][m, i]) for m, i in order}


def measure(work, maps, most=7, spread=0.05):
    """Run round after round, and return to the caller after each."""
    waiting, start = work, time.monotonic()
    for count in range(1, most + 1):
        random.shuffle(waiting)
        for item in waiting:
            seed = random.SystemRandom().randrange(1 << 30)
            for way in random.sample(list(item["ways"]), len(item["ways"])):
                item["runs"][way].append(maps[way[0]].once(item["ways"][way], seed))
        for item in waiting:
            (_, a), (_, b) = (best(item)[m] for m in ("ikeaht", "boost"))
            ratios = sorted(y["ns"] / x["ns"] for x, y in zip(a, b, strict=True))
            # Look at the middle, as another program can borrow a core in any run.
            mid = count // 2
            agree = ratios[mid + 1] / ratios[mid - 1] - 1 if count > 2 else math.inf
            item["spread"] = agree
        waiting = [i for i in waiting if i["spread"] > spread]
        minutes = (time.monotonic() - start) / 60
        print(
            f"round {count}: {len(waiting)} of {len(work)} open, {minutes:.0f} min",
            flush=True,
        )
        yield
        if not waiting:
            break


def table(path, fields, rows):
    path.parent.mkdir(exist_ok=True)
    with path.open("w", newline="") as f:
        out = csv.writer(f, lineterminator="\n")
        out.writerow(fields)
        out.writerows(rows)


def growth(maps, path):
    """Memory and the longest turn as a table fills, at the median of nine runs."""
    cell = BASE | {
        "op": "build",
        "entries": str(1 << 21),
        "workers": "1",
        "place": "near",
    }
    cell |= {"reserve": "0", "window": "64", "value": "8", "trace": "1"}
    rows = []
    for m, variant in maps.items():
        runs = [variant.trace(cell, seed) for seed in range(9)]
        for samples in zip(*runs, strict=True):
            rows.append(
                [m, *(round(median(column)) for column in zip(*samples, strict=True))]
            )
    table(path, ["map", "rows", "longest_ns", "resident", "peak", "requested"], rows)


def main():
    args, names, space = bench.parse()
    if len(names) != 1:
        sys.exit("name the machine, as in bench/publish.py 'Ryzen 9700X'")
    maps = {
        m: bench.Variant(v, args).build()
        for m, v in (("ikeaht", "."), ("boost", "boost"))
    }
    name = bench.HERE / "results" / names[0].lower().replace(" ", "-")
    everything = cells(bench.SPACE)
    chosen = cells(space)
    path, rows = name.with_suffix(".csv"), {}
    growth(maps, name.with_name(name.name + "-growth.csv"))
    if path.exists() and len(chosen) < len(everything):
        with path.open() as f:
            rows = {tuple(r[: len(AXES) + 1]): r for r in list(csv.reader(f))[1:]}
    work = [compare(cell, maps) for cell in chosen.values()]
    for _ in measure(work, maps):
        for item in work:
            keys = item["cell"]["keys"].split("/")[-1].removesuffix(".u64")
            cell = item["cell"] | {"keys": keys}
            for m, (way, runs) in best(item).items():
                key = (*(cell[a] for a in AXES), m)
                values = [f"{middle(runs, f):.4g}" for f in FIELDS]
                trust = [len(runs), f"{item['spread']:.3f}"]
                rows[key] = [*key, way["workers"], *values, *trust]
        head = [*AXES, "map", "team", *FIELDS, "runs", "spread"]
        table(path, head, (rows[k] for k in sorted(rows)))
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
