#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Report the service, memory and submission studies from verified confirmations."""

import argparse
import csv
import itertools
import json
import os
import subprocess as sp
import sys
from collections import defaultdict
from contextlib import contextmanager
from pathlib import Path
from statistics import geometric_mean, median

import results
import survey
import walks
from columns import expected_columns
from evaluate import RECIPES

# Geometry sweeps keep the whole cross. A hot stream and a cold stream
# with the same table can have quite different times but identical space.
AXES = {
    "queued": ("workers", "entries", "hit", "window"),
    "readers": ("origin",),
    "capacity": ("workers", "entries", "reserve", "domain", "value_bytes"),
    "records": ("dataset", "workers"),
}
SERVICE = ("pauses", "growth", "settlement")


def check_support(name, rows):
    """Reject missing *whole* cells, even if all surviving pairs agree."""
    recipe = RECIPES[name]
    cross = recipe.split.split(",")
    settings, _, requested = recipe.settings.partition(" --arms ")
    levels = {
        k: walks.levels(k, v) for k, v in (x.split("=") for x in settings.split())
    }
    if name == "records":
        levels["dataset"] = list(expected_columns())
    wanted = set(itertools.product(*(levels[k] for k in cross)))
    if len({r["seed"] for r in rows}) != 5:
        raise ValueError(f"{name} needs five placements")
    for i in range(5):
        trial = [r for r in rows if r["walk"] == i]
        if {tuple(r[k] for k in cross) for r in trial} != wanted:
            raise ValueError(f"incomplete {name} grid in walk {i}")
        if len({r["seed"] for r in trial}) != 1:
            raise ValueError("unpaired placement within a walk")
        for cell, arms in group(trial, cross):
            first = arms[0]
            expected = walks.arms(first, requested, walks.CONTROLS)
            if sorted(r["strategy"] for r in arms) != sorted(expected) or any(
                first[k] not in allowed for k, allowed in levels.items()
            ):
                raise ValueError(f"unexpected {name} comparison at {cell}")
        if name == "queued":
            for _, block in group(trial, ("workers", "entries", "hit")):
                if len({r["trace"] for r in block}) != 1:
                    raise ValueError("queued and span inputs differ")


def write(path, rows):
    rows = list(rows)
    if not rows:
        raise ValueError(f"no measurements for {path}")
    with path.open("w", newline="") as out:
        report = csv.DictWriter(out, list(rows[0]), lineterminator="\n")
        report.writeheader()
        report.writerows(rows)


def group(rows, keys):
    groups = defaultdict(list)
    for row in rows:
        groups[tuple(row[k] for k in keys)].append(row)
    for levels in sorted(groups):
        yield dict(zip(keys, levels, strict=True)), groups[levels]


def panels(name, rows):
    for settings, samples in group(rows, (*AXES[name], "strategy")):
        if sorted(r["walk"] for r in samples) != list(range(5)):
            raise ValueError(f"missing or repeated walk for {settings}")

        yield panel(name, settings, samples)


def resident(samples):
    """One fresh child per placement. Subtract its own input, then combine."""
    data = {}
    for metric in ("peak_rss", "final_rss"):
        increases = [r[metric] - r["baseline_rss"] for r in samples]
        data[metric] = median(increases)
    if data["final_rss"] <= 0 or data["peak_rss"] < data["final_rss"]:
        raise ValueError(f"inconsistent resident memory readings {data}")
    return data


def memory_report(rows):
    print("Workers   Hint   Cells   Lower peak    Median saving (peak / final)")
    for key, block in group(rows, ("workers", "reserve")):
        savings = defaultdict(list)
        for _, pair in group(block, ("entries", "domain", "value_bytes")):
            maps = {r["strategy"]: r for r in pair}
            for metric in ("peak_rss", "final_rss"):
                savings[metric].append(
                    1 - maps["ikeaht"][metric] / maps["boost"][metric]
                )
        peak, final = savings["peak_rss"], savings["final_rss"]
        print(
            f"{key['workers']:7} {key['reserve']:5}% {len(peak):7} {sum(v > 0 for v in peak):12}"
            f" {median(peak):17.1%} / {median(final):.1%}"
        )


def panel(name, settings, samples):
    def mean(field):
        return round(geometric_mean(r[field] for r in samples))

    def extent(field):
        values = [r[field] for r in samples]
        return {
            f"{field}_{fn.__name__}": int(fn(values)) if None not in values else None
            for fn in (min, max)
        }

    def count(field):
        values = {r[field] for r in samples}
        if len(values) != 1:
            raise ValueError(f"{field} varies for {settings}")
        return int(values.pop())

    return {
        **settings,
        "entries": count("entries"),
        "requests": count("requests"),
        **(resident(samples) if name == "capacity" else {}),
        "capacity": count("capacity"),
        **extent("key_bytes"),
        **extent("packed_value_bytes"),
        "source_entries_max": int(max(r["source_entries"] for r in samples)),
        "bytes": mean("allocated"),
        "min_bytes": int(min(r["allocated"] for r in samples)),
        "max_bytes": int(max(r["allocated"] for r in samples)),
        "storage_bytes": mean("storage_bytes"),
        "buffer_bytes": round(median(r["buffer_bytes"] for r in samples)),
        **({"top": count("top")} if name == "records" else {}),
        **(
            {
                "output_bytes": count("output_bytes"),
                "peak_rss": median(x["peak_rss"] for x in samples),
                "output_rss": median(x["output_rss"] for x in samples),
            }
            if "output_bytes" in samples[0]
            else {}
        ),
        **(
            {
                key: round(geometric_mean(r[key] for r in samples), 5)
                for key in ("ns", "cpu_ns")
            }
            if name in ("queued", "records")
            else {}
        ),
    }


def calls(root, rows):
    # The per-cell survey has already checked traces, raw file hashes
    # and rotation order. Return to raw samples for *run* maxima.
    for r in rows:
        if r["job"] != "growth":
            continue
        path = root / f"w{r['walk']:04d}-{r['cell']:03d}.csv"
        with path.open() as f:
            for x in csv.DictReader(f):
                if x["strategy"] == r["strategy"] and int(x["rep"]):
                    yield {k: int(v) if v.isdigit() else v for k, v in x.items()}


def interruptions(records, rows, name):
    keys = ("workers", "window", "reserve")
    if name == "settlement":
        keys += ("entries",)
    keys += ("strategy",)
    for settings, trials in group(records, keys):

        def samples(k, trials=trials):
            return [r[k] for r in trials]

        if len(trials) != 15 or len(set(samples("seed"))) != 5:
            raise ValueError(f"incomplete service comparison for {settings}")
        for t in trials:
            n, m, w = t["entries"], t["workers"], t["window"]
            parts = [n * (i + 1) // m - n * i // m for i in range(m)]
            if sum((length + w - 1) // w for length in parts) != t["submit_calls"]:
                raise ValueError(f"wrong exposure count for {settings}")
        peaks = samples("submit_max_ns")
        summary = {
            **settings,
            "trials": len(trials),
            "min_max_ns": min(peaks),
            "median_max_ns": median(peaks),
            "setup_median_ns": median(samples("setup_ns")),
            "setup_max_ns": max(samples("setup_ns")),
            "early_over200": sum(samples("early_submit_over200")),
            "debt_median_ns": median(samples("remaining_ns")),
            "debt_max_ns": max(samples("remaining_ns")),
            "median_steps": median(samples("maintenance_calls")),
        }
        for stage in ("submit", "close", "progress", "maintenance"):
            for key, op in (("calls", sum), ("max_ns", max), ("over200", sum)):
                field = stage + "_" + key
                summary[field] = op(samples(field))
        if name == "pauses":
            # Throughput has no per-call timers. Require identical traces
            # rather than assuming two separate draws happened to match.
            clean = [
                r
                for r in rows
                if r["job"] == "build" and all(r[k] == v for k, v in settings.items())
            ]
            if len(clean) != 5 or {(r["seed"], r["trace"]) for r in clean} != {
                (r["seed"], r["trace"]) for r in trials
            }:
                raise ValueError(f"different inputs to the two clocks for {settings}")
            for key in ("ns", "cpu_ns"):
                summary[key] = round(geometric_mean(r[key] for r in clean), 5)
        yield summary


def windows(records):
    # Show the same intermediate window on every input. Never select
    # one particularly smooth run or stitch together its best calls.
    for settings, trials in group(
        (x for x in records if x["window"] == 64), ("reserve", "strategy")
    ):
        bins = defaultdict(list)
        for t in trials:
            trace = t["submit_peaks"].rstrip("|").split("|")
            if len(trace) * 16384 != t["entries"]:
                raise ValueError("unexpected number of interruption intervals")
            for i, observation in enumerate(trace):
                at, ns = map(int, observation.split("/"))
                if at // 16384 != i or at % 64 or ns <= 0:
                    raise ValueError("misplaced peak")
                bins[i].append(ns)
            if max(bins[i][-1] for i in bins) != t["submit_max_ns"]:
                raise ValueError("interruption intervals lost the maximum")
        for i, times in bins.items():
            yield {
                **settings,
                "end": (i + 1) * 16384,
                "median_max_ns": median(times),
                "worst_ns": max(times),
            }


@contextmanager
def snapshots(views, driver):
    """Use one binary for the whole replay and verify each record before reducing."""
    ledger = views / "manifest.json"
    if driver:
        views.mkdir(parents=True, exist_ok=True)
        if ledger.exists():
            raise ValueError(f"{ledger} already exists. Omit --trajectory to reuse it")
        record = {"binary": survey.digest(driver), "files": {}}
    else:
        record = json.loads(ledger.read_bytes())

    def read(name, args, env=None):
        path = views / name
        if driver:
            cmd = [driver, *args]
            with path.open("w") as f:
                sp.run(cmd, check=True, stdout=f, env=env)
            record["files"][name] = survey.digest(path)
        if survey.digest(path) != record["files"][name]:
            raise ValueError(f"changed memory measurements in {path}")
        with path.open() as f:
            points = list(csv.DictReader(f))
        return points

    yield read
    if driver:
        if survey.digest(driver) != record["binary"]:
            raise ValueError("trajectory driver changed")
        survey.save(ledger, record)


def replay(root, rows, driver, sources=None):
    """Run the same trace outside the throughput clock, or verify its saved readings."""
    views = root / "residency"
    with snapshots(views, driver) as read:
        for r in rows:
            # One invocation replays both participants in separate processes.
            if r["strategy"] != "ikeaht":
                continue
            fields = [
                "job",
                "workers",
                "window",
                "reserve",
                "seed",
                "cpus",
                "order",
                "probes",
            ]
            env = None
            if sources:
                name = f"walk-{r['walk']}-{r['dataset']}-{r['workers']}.csv"
                fields += ["requests", "width", "depth", "dataset", "labels"]
                source = sources[r["dataset"]][0]
                if driver:
                    env = dict(os.environ, IKEA_HT_TRAIN=source["path"])
            elif (r["job"], r["window"]) == ("growth", 64):
                name = f"walk-{r['walk']}-reserve-{r['reserve']}.csv"
                fields += ["entries", "domain", "value_bytes"]
            else:
                continue
            points = read(name, [f"{k}={r[k]}" for k in fields], env)
            if any(int(p[k]) != r[k] for p in points for k in ("seed", "trace")):
                raise ValueError(
                    f"memory replay uses a different input in {views / name}"
                )
            yield r, points


def growth_points(replays):
    for r, points in replays:
        start = {}
        end = set()
        for row in points:
            arm = row["strategy"]
            if any(int(row[k]) != r[k] for k in ("reserve", "window")):
                raise ValueError("memory replay uses a different growth setting")
            if row["stage"] == "input":
                start[arm] = row
            else:
                if row["stage"] == "settled" and int(row["submitted"]) == r["entries"]:
                    end.add(arm)
                yield r["walk"], start[arm], row
        if end != {"ikeaht", "boost"}:
            raise ValueError("incomplete growth replay")


def group_memory(rows, replays):
    index = {(r["walk"], r["cell"], r["strategy"]): r for r in rows}
    for ref, points in replays:
        if sorted(p["strategy"] for p in points) != ["boost", "ikeaht"]:
            raise ValueError("incomplete count replay")
        for p in points:
            row = index[ref["walk"], ref["cell"], p["strategy"]]
            if any(p[k] != str(row[k]) for k in ("dataset", "workers", "entries")):
                raise ValueError("count replay differs from timed grouping")
            row["output_bytes"] = int(p["output_bytes"])
            for name in ("output_rss", "peak_rss"):
                row[name] = int(p[name]) - int(p["baseline_rss"])
            if (
                row["peak_rss"] < row["output_rss"]
                or row["output_bytes"] != row["entries"] * 16
            ):
                raise ValueError("inconsistent count memory snapshot")


def trajectory(points, widths=False):
    series = defaultdict(dict)
    for walk, base, r in points:
        key = (int(r["reserve"]), r["strategy"], r["stage"], int(r["submitted"]))
        if walk in series[key]:
            raise ValueError(f"repeated memory reading at {key}")
        series[key][walk] = {
            "live": int(r["live"]),
            "capacity": int(r["capacity"]),
            "bytes": int(r["bytes"]),
            "source_entries": int(r["source_entries"] or 0),
            "rss": int(r["rss"]) - int(base["rss"]),
            "peak_rss": int(r["peak_rss"]) - int(base["rss"]),
            "minor_faults": int(r["minor_faults"]) - int(base["minor_faults"]),
        }
        if widths:
            for field in ("key_bytes", "packed_value_bytes"):
                series[key][walk][field] = int(r[field]) if r[field] else None
    for (reserve, arm, stage, end), observations in series.items():
        if len(observations) != 5:
            raise ValueError(f"missing memory observation at {end}")
        data = list(observations.values())
        if any(x["live"] != end for x in data):
            raise ValueError(f"unexpected deferred tail at {end}")
        yield {
            "reserve": reserve,
            "strategy": arm,
            "stage": stage,
            "end": end,
            **{
                k: median(r[k] for r in data) if data[0][k] is not None else ""
                for k in data[0]
            },
        }


# Reuse the growth confirmation's placements on a longer stream. Each
# API type and hint gets its own fresh process per implementation.
PROFILES = ("u64", "u32-in-u64", "u32", "set32")
SEEDS = (192664362, 792245353, 65510077, 3669981188, 740723236)
END = 1 << 23
# 75% full on either side of the change, plus both sides of the resize.
INSERTS = (4718592, 5111808, 5115904, 6291456)


def packing(root, driver):
    traces = {}
    with snapshots(root / "residency", driver) as read:
        for kind in PROFILES:
            points = []
            for walk, seed in enumerate(SEEDS):
                for reserve in (0, 75):
                    rows = read(
                        f"{kind}-{seed}-{reserve}.csv",
                        [
                            f"types={kind}",
                            f"seed={seed}",
                            f"reserve={reserve}",
                            f"entries={END}",
                        ],
                    )
                    # Same pairs through two APIs. The set has no values.
                    key = (kind.removesuffix("-in-u64"), seed)
                    for r in rows:
                        if (
                            r["types"] != kind
                            or int(r["seed"]) != seed
                            or traces.setdefault(key, r["trace"]) != r["trace"]
                        ):
                            raise ValueError(
                                f"unmatched packing input for {kind}, seed {seed}"
                            )
                    ref = {
                        "walk": walk,
                        "reserve": reserve,
                        "entries": END,
                        "window": 64,
                    }
                    for point in growth_points([(ref, rows)]):
                        r = point[2]
                        if r["stage"] == "settled" or (
                            r["stage"] == "insert" and int(r["submitted"]) in INSERTS
                        ):
                            points.append(point)
            rows = list(trajectory(points, widths=True))
            if len(rows) != 4 * (len(INSERTS) + 1):
                raise ValueError(f"incomplete packing replay for {kind}")
            for r in rows:
                yield {"types": kind, **r}


def summarize(name, root, out, driver=None):
    if name == "packing":
        table = list(packing(root, driver))
        out.mkdir(exist_ok=True, parents=True)
        write(out / "packing.csv", table)
        return
    _, rows = results.capture(root, name)
    check_support(name, rows)
    if name == "records":
        sources = json.loads((root / "manifest.json").read_bytes())["datasets"]
        if any(
            [file["sha256"] for file in sources[key]] != [digest]
            for key, digest in expected_columns().items()
        ):
            raise ValueError("the input columns differ from the published projections")
        if driver or (root / "residency/manifest.json").exists():
            group_memory(rows, replay(root, rows, driver, sources))
    out.mkdir(exist_ok=True, parents=True)
    if name in AXES:
        data = list(panels(name, rows))
        write(out / f"{name}.csv", data)
        if name == "capacity":
            memory_report(data)
        return
    records = list(calls(root, rows))
    table = list(interruptions(records, rows, name))
    write(out / f"{name}.csv", table)
    # This leaves the attribution of time to the ordinary build driver.
    if name == "settlement":
        print("       Inputs", end="    ")
    print(
        "               Rows   Hint     Calls    >200 µs    Median max    Worst     Max debt"
    )
    for t in table:
        if name == "settlement":
            print(f"{t['entries']:13,}", end="    ")
        print(
            f"{t['strategy']:7} {t['workers']:2}w {t['window']:6} {t['reserve']:4}%"
            f" {t['submit_calls']:9} {t['submit_over200']:9} "
            f"{t['median_max_ns'] / 1000:10.1f} µs {t['submit_max_ns'] / 1000:9.1f} µs"
            f" {t['debt_max_ns'] / 1000:9.1f} µs"
        )
    if name == "pauses":
        write(out / "intervals.csv", windows(records))
        write(
            out / "trajectory.csv",
            trajectory(growth_points(replay(root, rows, driver))),
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("study", choices=(*AXES, *SERVICE, "packing"))
    parser.add_argument("confirmation", help="Run name under runs/")
    parser.add_argument(
        "--out", type=Path, help="Defaults to the run's report directory"
    )
    parser.add_argument(
        "--trajectory",
        type=Path,
        help="Collect a memory replay with this executable. Omit to use a saved replay.",
    )
    args = parser.parse_args()
    root = survey.folder(args.confirmation)
    if args.trajectory and args.study not in ("pauses", "records", "packing"):
        parser.error("--trajectory applies to pauses, records or packing")
    out = args.out or root / "report"
    summarize(args.study, root, out, args.trajectory)
    print(f"Measurements in {out}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, sp.CalledProcessError) as e:
        sys.exit(f"measurements: {e}")
