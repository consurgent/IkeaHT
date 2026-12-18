# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Accounting and reproducibility of the performance figures."""

import unittest
from pathlib import Path
from unittest.mock import patch

import measurements
import results


class Measurements(unittest.TestCase):
    def test_require_the_whole_comparison(self):
        rows = [
            {
                "job": "freeze",
                "origin": n,
                "workers": 8,
                "strategy": "readers",
                "entries": 52127,
                "reserve": 100,
                "domain": "wide",
                "value_bytes": 2,
                "order": "linear",
                "walk": i,
                "seed": 100 + i,
            }
            for i in range(5)
            for n in (1, 2, 4, 8)
        ]
        measurements.check_support("readers", rows)
        for bad in (
            rows[1:],
            rows[::2],
            [*rows, rows[0]],
            [r | {"seed": 1} for r in rows],
        ):
            with self.assertRaises(ValueError):
                measurements.check_support("readers", bad)

    def test_worst_run_and_typical_intervals_are_different(self):
        trials = [
            {
                "strategy": "ikeaht",
                "reserve": 0,
                "window": 64,
                "entries": 32768,
                "submit_max_ns": max(a, b),
                "submit_peaks": f"64/{a}|16384/{b}|",
            }
            for a, b in [(900, 100), (150, 850), (250, 200)]
        ]
        left, right = measurements.windows(trials)
        self.assertEqual((left["median_max_ns"], right["median_max_ns"]), (250, 200))
        self.assertEqual((left["worst_ns"], right["worst_ns"]), (900, 850))
        for trace in ("128/900|", "128/900|16000/100|", "128/500|16384/100|"):
            trials[0]["submit_peaks"] = trace
            with self.assertRaises(ValueError):
                list(measurements.windows(trials))

    def test_every_child_has_its_own_resident_baseline(self):
        points = []
        for walk, base in enumerate((16, 21, 30, 44, 65)):
            before = {"rss": base, "minor_faults": 30}
            after = {
                "reserve": 0,
                "strategy": "boost",
                "stage": "settled",
                "submitted": 100,
                "live": 100,
                "capacity": 119,
                "bytes": 2048,
                "source_entries": "",
                "rss": base + 12,
                "peak_rss": base + 20,
                "minor_faults": 34,
            }
            points.append((walk, before, after))
        (sample,) = measurements.trajectory(points)
        self.assertEqual(
            (sample["rss"], sample["peak_rss"], sample["minor_faults"]), (12, 20, 4)
        )
        for bad in (points[:-1], [*points, points[0]]):
            with self.assertRaises(ValueError):
                list(measurements.trajectory(bad))

    def test_subtract_input_before_combining_placements(self):
        samples = [
            {"baseline_rss": base, "peak_rss": high, "final_rss": final}
            for base, high, final in [(10, 48, 36), (20, 33, 32), (70, 91, 87)]
        ]
        self.assertEqual(
            measurements.resident(samples), {"peak_rss": 21, "final_rss": 17}
        )

    def test_count_replay_follows_the_original_groups(self):
        cell = {"dataset": "visits", "workers": 8, "entries": 121, "walk": 1, "cell": 4}
        rows = [cell | {"strategy": name} for name in ("ikeaht", "boost")]
        points = [
            {k: str(v) for k, v in row.items()}
            | {
                "baseline_rss": 600,
                "output_rss": 2700,
                "peak_rss": peak,
                "output_bytes": 1936,
            }
            for row, peak in zip(rows, (2800, 3300), strict=True)
        ]
        measurements.group_memory(rows, [(cell, points[::-1])])
        self.assertEqual([r["peak_rss"] for r in rows], [2200, 2700])
        self.assertEqual([r["output_rss"] for r in rows], [2100, 2100])
        for bad in (points[:1], [points[0], points[1] | {"entries": 122}]):
            with self.assertRaises(ValueError):
                measurements.group_memory(rows, [(cell, bad)])

    def test_packing_requires_matching_types_and_confirmed_input(self):
        def read(name, args):
            settings = dict(x.split("=") for x in args)
            rows = []
            for arm in ("ikeaht", "boost"):
                for stage, end in (("input", 0), ("insert", 4), ("settled", 8)):
                    rows.append(
                        dict(
                            settings,
                            stage=stage,
                            strategy=arm,
                            window=64,
                            live=end,
                            submitted=end,
                            capacity=8,
                            source_entries=0,
                            bytes=2,
                            key_bytes="0" if arm == "ikeaht" else "",
                            packed_value_bytes="1" if arm == "ikeaht" else "",
                            rss=end,
                            peak_rss=end,
                            minor_faults=0,
                            trace=trace[settings["types"]],
                        )
                    )
            return rows

        trace = {"u32": "map", "u32-in-u64": "map"}
        with (
            patch.object(measurements, "PROFILES", tuple(trace)),
            patch.object(measurements, "INSERTS", (4,)),
            patch.object(measurements, "END", 8),
            patch.object(measurements, "snapshots") as snapshots,
        ):
            snapshots.return_value.__enter__.return_value = read
            points = list(measurements.packing(Path("check"), None))
            self.assertEqual(len(points), 16)
            for point in points:
                self.assertEqual(
                    point["key_bytes"], 0 if point["strategy"] == "ikeaht" else ""
                )
            trace["u32-in-u64"] = "other"
            with self.assertRaisesRegex(ValueError, "unmatched"):
                list(measurements.packing(Path("check"), None))


class Results(unittest.TestCase):
    def test_setup_and_paired_range(self):
        rows = [
            {
                "workers": 8,
                "walk": i,
                "strategy": name,
                "select": 7,
                "ns": 1,
                "cpu_ns": 3,
                "allocated": 500,
                "first_with_build_ns": 10,
                "phase_with_build_ns": cost,
                "phase_with_build_cpu_ns": 19,
            }
            for i in range(5)
            for name, cost in (("frozen", 2), ("boost", 2**i))
        ]
        _, measured = results.reduce_panel(rows, ("select",))
        self.assertEqual(
            measured, ("7", 8, "frozen", "2", "19", 500, "10", "1", "0.5", "8")
        )
        with self.assertRaisesRegex(ValueError, "missing paired walk"):
            list(results.reduce_panel(rows[:-1], ("select",)))
        with self.assertRaisesRegex(ValueError, "duplicate treatment"):
            list(results.reduce_panel(rows + [rows[0]], ("select",)))
