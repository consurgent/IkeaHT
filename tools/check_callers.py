# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Exercise actual linked callers, including their full postcondition checks."""

import argparse
import csv
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from observations import estimates
from walks import CONTROLS, PEERS, SERVICE, arms


def check(root, path, cpus, available):
    verify = unittest.TestCase()
    operators = root / "benchmark"
    slice_driver = operators / "slice"

    def reject(executable, arg, diagnostic):
        trial = subprocess.run(
            [executable, arg], check=False, capture_output=True, timeout=15, text=True
        )
        verify.assertGreater(trial.returncode, 0, arg)
        verify.assertIn(diagnostic, trial.stderr, arg)

    reject(operators / "ownership", "cpus=1x", "cpus=1x")
    reject(operators / "ownership", "depth=1", "depth>=2")
    reject(operators / "applications", "requests=-33", "requests=-33")
    reject(slice_driver, "strategies=boost,boost", "distinct")
    reject(operators / "ownership", "strategies=unknown", "unknown strategy")
    usage = subprocess.check_output([slice_driver, "--help"], text=True)
    verify.assertIn("strategies=" + ",".join(CONTROLS["slice"]), usage)

    def run(job, workers, window=17, peers=False, **options):
        cell = dict(job=job, workers=workers, window=window, **options)
        choices = arms(cell, None, CONTROLS)
        if peers:
            program = operators / "peers"
            choices = [*choices, *PEERS]
        elif job == "slice":
            program = slice_driver
        elif job in SERVICE:
            program = operators / "service"
        elif job in {"join", "group", "text", "bfs"}:
            program = operators / "applications"
        else:
            program = operators / "ownership"
        args = [
            program,
            *[f"{k}={v}" for k, v in cell.items()],
            "reps=2",
        ]
        if cpus:
            args.append("cpus=" + ",".join(map(str, cpus[:workers])))
        with path.open("w") as out:
            subprocess.run(args, stdout=out, check=True, timeout=60)
        rows = {r["strategy"]: r for r in estimates(path, cell, choices, 2)}
        verify.assertEqual(list(rows), choices)
        if job in {"join", "text", "bfs"}:
            for row in rows.values():
                verify.assertGreater(row["phase_with_build_ns"], 0)
                verify.assertGreaterEqual(row["first_with_build_ns"], row["first_ns"])
        verify.assertEqual(len({r["trace"] for r in rows.values()}), 1)
        if workers > 1 and job in {"join", "text", "bfs"}:
            verify.assertEqual(rows["boost_move"]["boost_api"], "flat.find")
            verify.assertGreater(rows["boost_move"]["index_build_ns"], 0)
            bulk = options.get("submission") != "queued" and (
                window > 1 or options.get("submission") == "buffered"
            )
            verify.assertEqual(
                rows["boost_cvisit"]["boost_api"],
                "concurrent.bulk_cvisit" if bulk else "concurrent.cvisit",
            )
        return rows

    # Both producer lengths have tails. Equal keys can cross windows and
    # producers. The drivers validate every delivered value or final counter.
    stream = {"entries": 769, "requests": 6557, "repeats": 7, "spacing": 3, "skew": 31}
    for window in (1, 2, 15, 16, 17, 256):
        count = run("count", 2, window, **stream)
        if window == 1:
            verify.assertEqual(count["boost"]["boost_api"], "concurrent.visit")
        else:
            verify.assertEqual(count["boost"]["boost_api"], "concurrent.bulk_visit")
            verify.assertEqual(count["boost_scalar"]["boost_api"], "concurrent.visit")
        for hit in (0, 47, 100):
            read = run("read", 2, window, hit=hit, **stream)
            verify.assertEqual(read["boost"]["boost_api"], "flat.find")
            verify.assertEqual(
                read["boost_cvisit"]["boost_api"],
                "concurrent.cvisit" if window == 1 else "concurrent.bulk_cvisit",
            )
    verify.assertEqual(run("count", 1, **stream)["boost"]["boost_api"], "flat.find")

    def build(workers, **options):
        return run("build", workers, entries=4099, requests=4099, **options)["boost"]

    one = build(1)
    two = build(2)
    verify.assertEqual(one["boost_api"], "flat.insert_or_assign")
    verify.assertEqual(two["boost_api"], "concurrent.insert_or_assign")
    verify.assertEqual(two["trace"], one["trace"])
    shuffled = build(2, order="shuffle")["trace"]
    # Pin the order across standard libraries, including hosts that
    # cannot run the Linux service measurements.
    verify.assertEqual(shuffled, 5512028504178779757)
    verify.assertNotEqual(one["trace"], shuffled)
    verify.assertNotEqual(two["trace"], build(2, value_bytes=2)["trace"])

    if available >= 3:
        verify.assertEqual(build(3)["trace"], one["trace"])
        run("count", 3, **stream)
        run("read", 3, hit=47, **stream)

    for workers in range(1, min(available, 3) + 1):
        run("bfs", workers, labels="mixed", root="sample", hops=2)
        run(
            "text",
            workers,
            documents=7,
            passages=11,
            record_bytes=103,
            source="heldout",
        )
        for order in ("recorded", "shuffle", "sorted"):
            group = run("group", workers, requests=16391, order=order)
            verify.assertEqual(
                group["boost"]["boost_api"],
                "flat.subscript" if workers == 1 else "concurrent.try_emplace_or_visit",
            )
    for submit in ("queued", "window", "buffered"):
        run(
            "join",
            2,
            requests=9779,
            select=17,
            submission=submit,
            labels="mixed",
            order="recorded",
        )
    for task in ("read", "increment", "assign", "mixed"):
        run("slice", 1, entries=313, requests=313, probes=64, task=task)
        if (operators / "peers").is_file():
            for window in (1, 17, 103):
                run(
                    "slice", 1, window, peers=True, entries=313, requests=313, task=task
                )
    if sys.platform == "darwin":
        reject(operators / "ownership", "cpus=1", "unpinned")
        reject(operators / "ownership", "pmu=1", "without hardware counters")
        return
    counts = run("group", 2, window=64, requests=16391, order="recorded")
    replay = subprocess.check_output(
        [
            operators / "trajectory",
            "job=group",
            "workers=2",
            "requests=16391",
            "order=recorded",
        ],
        text=True,
        timeout=30,
    )
    snapshots = {r["strategy"]: r for r in csv.DictReader(replay.splitlines())}
    verify.assertEqual(snapshots.keys(), counts.keys())
    for arm, row in snapshots.items():
        verify.assertEqual(int(row["trace"]), counts[arm]["trace"])
        verify.assertEqual(int(row["output_bytes"]), 16 * counts[arm]["entries"])
        verify.assertGreaterEqual(
            int(row["peak_rss"]), max(int(row["output_rss"]), int(row["released_rss"]))
        )
    verify.assertEqual(
        run("growth", 2, entries=4099, requests=4099, order="shuffle")["ikeaht"][
            "trace"
        ],
        shuffled,
    )
    for job in SERVICE:
        for size, kind in ((1, "queued"), (73, "span")):
            results = run(job, 2, size, origin=1, entries=91299, requests=91299)
            if job == "growth":
                native = results.pop("boost")
                verify.assertEqual(native["boost_api"], "concurrent.insert_or_assign")
                verify.assertEqual(
                    native["build_call"], "individual" if size == 1 else "loop"
                )
                verify.assertEqual(
                    native["submit_calls"], results["ikeaht"]["submit_calls"]
                )
                verify.assertEqual(native["maintenance_calls"], 0)
            verify.assertEqual({row["build_call"] for row in results.values()}, {kind})
    for size in (1, 64, 256):
        trial = run("growth", 1, size, reserve=0, entries=52903, requests=52903)
        verify.assertEqual(trial["boost"]["boost_api"], "flat.insert_or_assign")
        for r in trial.values():
            verify.assertEqual(r["submit_calls"], 2 * ((52903 + size - 1) // size))
            verify.assertGreaterEqual(r["capacity"], 52903)
    # A partial final wave can leave live below submitted until close.
    # The memory replay must charge both generations without forcing a drain.
    replay = subprocess.check_output(
        [
            operators / "trajectory",
            "entries=52903",
            "window=64",
            "order=linear",
            "domain=spaced",
            "value_bytes=0",
        ],
        text=True,
        timeout=30,
    )
    snapshots = list(csv.DictReader(replay.splitlines()))
    for arm in ("ikeaht", "boost"):
        points = [r for r in snapshots if r["strategy"] == arm]
        verify.assertEqual(points[0]["stage"], "input")
        verify.assertEqual(points[-1]["stage"], "settled")
        verify.assertEqual(int(points[-1]["live"]), 52903)
        verify.assertEqual(int(points[-1]["trace"]), trial[arm]["trace"])
        verify.assertTrue(all(int(r["peak_rss"]) >= int(r["rss"]) for r in points))
        if arm == "ikeaht":
            insert = [r for r in points if r["stage"] == "insert"]
            verify.assertLess(int(insert[-1]["live"]), 52903)
            verify.assertEqual(int(points[-1]["source_entries"]), 0)

    reject(operators / "trajectory", "types=other", "expected types=")
    traces = {}
    for kind in ("u32", "u32-in-u64", "set32"):
        replay = subprocess.check_output(
            [operators / "trajectory", f"types={kind}", "entries=57197"],
            text=True,
            timeout=30,
        )
        final = {
            r["strategy"]: r
            for r in csv.DictReader(replay.splitlines())
            if r["stage"] == "settled"
        }
        verify.assertEqual(final.keys(), {"boost", "ikeaht"})
        for row in final.values():
            verify.assertEqual(row["types"], kind)
            verify.assertEqual(int(row["live"]), 57197)
        row = final["ikeaht"]
        verify.assertEqual(int(row["key_bytes"]), 1)
        verify.assertEqual(int(row["packed_value_bytes"]), 0 if kind == "set32" else 4)
        verify.assertEqual(row["trace"], final["boost"]["trace"])
        traces[kind] = row["trace"]
    verify.assertEqual(traces["u32"], traces["u32-in-u64"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    args = parser.parse_args()
    cpus = [] if sys.platform == "darwin" else sorted(os.sched_getaffinity(0))
    available = len(cpus) or os.cpu_count() or 1
    if available < 2:
        sys.exit("caller checks require two available logical CPUs")
    with tempfile.TemporaryDirectory() as folder:
        check(args.build, Path(folder) / "trial.csv", cpus, available)
    print("Verified native calls, rotation order, trace identity and result checks")
