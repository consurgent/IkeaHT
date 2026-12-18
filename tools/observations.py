# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Check paired rotations and compute costs from preserved raw observations."""

import csv
import hashlib
from statistics import median

from walks import SERVICE


def service_summary(rows):
    # RSS high water belongs to one run in a fresh process. Normalize
    # against that same run's larger endpoint before aggregating.
    result = {}
    if "build_call" in rows[0]:
        native = rows[0].get("strategy") == "boost"
        choices = ("individual", "loop") if native else ("queued", "span")
        kind = choices[int(rows[0]["window"]) != 1]
        if any(r["build_call"] != kind for r in rows):
            raise ValueError(f"expected {kind} submission throughout the service trial")
        result["build_call"] = kind
    endpoints, storage, peaks = [], [], []
    for r in rows:
        baseline = int(r["baseline_rss"])
        # The last snapshot follows source retirement. It can still add a
        # page after the kernel high-water reading, even on a fresh build.
        end = max(int(r["initial_rss"]), int(r["final_rss"]))
        peaks.append(max(end, int(r["peak_rss"])))
        endpoint = end - baseline
        peak = peaks[-1] - baseline
        if endpoint > 0:
            endpoints.append(peak / endpoint)
        # A larger persistent lane pool inflates both RSS endpoints.
        # Keep a separate comparison against table allocation alone.
        requested = int(r.get("storage_bytes", 0))
        if requested:
            storage.append(peak / requested)
    for key, ratios in (("peak_factor", endpoints), ("peak_to_storage", storage)):
        if len(ratios) == len(rows):
            result[key] = median(ratios)
            result["max_" + key] = max(ratios)
    result["peak_rss"] = median(peaks)
    for key in [
        "baseline_rss",
        "initial_rss",
        "final_rss",
        "change_ns",
        "initial_bytes",
    ]:
        result[key] = median(int(r[key]) for r in rows)
    result["max_change_ns"] = max(int(r["change_ns"]) for r in rows)
    if "max_submit_offset" in rows[0]:
        worst = max(rows, key=lambda r: int(r["submit_max_ns"]))
        result["max_submit_offset"] = int(worst["max_submit_offset"])
        result["early_submit_over200"] = sum(
            int(r["early_submit_over200"]) for r in rows
        )
        for key in ["minor_faults", "preemptions"]:
            result[key] = median(int(r[key]) for r in rows)
    phases = ["submit", "progress", "maintenance"]
    if "close_calls" in rows[0]:
        phases.append("close")
    for phase in phases:
        for field in ["calls", "over100", "over200", "max_ns"]:
            key = phase + "_" + field
            reduce = max if field == "max_ns" else sum
            result[key] = reduce(int(r[key]) for r in rows)
    return result


def counters(rows, metrics):
    """Keep local study counters with their evidence. Never count the warmup."""
    for metric in metrics:
        if not metric.startswith("raw."):
            continue
        numerator, sep, denominator = metric[4:].partition("/")
        if not numerator or (sep and not denominator) or "/" in denominator:
            raise ValueError(f"expected raw.field or raw.count/total, got {metric}")
        values = []
        for sample in rows:
            if not sample.get(numerator) or (sep and not sample.get(denominator)):
                break
            n = int(sample[numerator])
            d = int(sample[denominator]) if sep else 1
            if n < 0 or d <= 0:
                break
            values.append(n / d if sep else n)
        yield metric, median(values) if values and len(values) == len(rows) else None


def index_costs(rows, requests):
    """Include the index once and the first pass, even when it primes later passes."""
    first = rows[0]
    if any(r["setup_ns"] != first["setup_ns"] for r in rows):
        raise ValueError("expected one index build per participant")
    setup = int(first["setup_ns"])
    n = len(rows) * requests
    result = {
        "first_with_build_ns": (setup + int(first["wall_ns"])) / requests,
        "phase_with_build_ns": (setup + sum(int(r["wall_ns"]) for r in rows)) / n,
    }
    if "setup_cpu_ns" in first:
        result["phase_with_build_cpu_ns"] = (
            int(first["setup_cpu_ns"]) + sum(int(r["cpu_ns"]) for r in rows)
        ) / n
    return result


def estimates(file, cell, strategies, reps, metrics=()):
    with file.open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != (reps + 1) * len(strategies):
        raise ValueError(f"incomplete comparison {file}")
    realized = {}
    if cell["job"] == "bfs":
        realized = {
            k: int(rows[0][k])
            for k in (
                "requests",
                "entries",
                "start_row",
                "levels",
                "reached",
                "peak_frontier",
                "edges",
            )
        }
        cell = cell | realized
    elif cell["job"] == "text":
        realized = {
            k: int(rows[0][k])
            for k in ("requests", "entries", "assigned", "identified", "voting")
        }
        cell = cell | realized
    elif cell["job"] == "join":
        realized = {k: int(rows[0][k]) for k in ("entries", "selected", "sum")}
        cell = cell | realized
    elif cell["job"] == "group":
        realized = {k: int(rows[0][k]) for k in ("entries", "top")}
        cell = cell | realized
    samples = {name: [] for name in strategies}
    trace_keys = [
        k
        for k in (
            "hits",
            "adjacent",
            "duplicates",
            "trace",
            "oracle",
            "reads",
            "read_hits",
        )
        if k in rows[0]
    ]
    independent = cell.get("stream") == "independent"
    traces = []
    for i, r in enumerate(rows):
        if any(str(v) != r[k] for k, v in cell.items()):
            raise ValueError(f"mismatched cell in {file}")
        rep, position = divmod(i, len(strategies))
        trace = {k: int(r[k]) for k in trace_keys}
        if not position and (not rep or independent):
            traces.append(trace)
        if trace != traces[-1]:
            raise ValueError(f"input trace changed in {file} at rotation {rep}")
        if (rep, position, strategies[(rep + position) % len(strategies)]) != (
            int(r["rep"]),
            int(r["position"]),
            r["strategy"],
        ):
            raise ValueError(f"wrong rotation in {file}")
        if rep:
            samples[r["strategy"]].append(r)

    def workloads():
        if not trace_keys:
            return {}
        if cell["job"] == "build" or cell["job"] in SERVICE:
            return {"trace": traces[0]["trace"]}
        if cell["job"] == "bfs":
            # The trace identifies the serial traversal and index order.
            # Parallel frontier order depends on first discovery.
            return {
                "trace": traces[0]["trace"],
                "scratch_bytes": median(series(name, "scratch_bytes")),
            }
        blocks = traces[1:] if independent else traces
        requests = cell["requests"] * len(blocks)
        if independent:
            payload = b"".join(x["trace"].to_bytes(8, "little") for x in blocks)
            identity = hashlib.sha256(payload).hexdigest()
        else:
            identity = blocks[0]["trace"]
        return {
            **(
                {
                    "oracle": blocks[0]["oracle"],
                    "reads": blocks[0]["reads"],
                    "read_hit_fraction": blocks[0].get("read_hits", blocks[0]["hits"])
                    / blocks[0]["reads"]
                    if blocks[0]["reads"]
                    else None,
                }
                if cell["job"] == "slice"
                else {}
            ),
            **(
                {
                    "selected_fraction": cell["selected"] / requests,
                    "selected_hit_fraction": blocks[0]["hits"] / cell["selected"]
                    if cell["selected"]
                    else None,
                    "selected_adjacent_fraction": blocks[0]["adjacent"]
                    / cell["selected"]
                    if cell["selected"]
                    else None,
                }
                if cell["job"] == "join"
                else {}
            ),
            "hit_fraction": sum(x["hits"] for x in blocks) / requests,
            "adjacent_fraction": sum(x["adjacent"] for x in blocks) / requests,
            "duplicate_fraction": sum(x["duplicates"] for x in blocks) / requests,
            "trace": identity,
        }

    def phases(name):
        if "adjacent" not in rows[0] or cell["job"] == "slice":
            return {}
        # Include the warm-up in first-call and whole-phase costs only.
        phase = [r for r in rows if r["strategy"] == name]
        n = cell["requests"] * len(phase)
        return {
            "first_ns": int(phase[0]["wall_ns"]) / cell["requests"],
            "phase_ns": sum(int(r["wall_ns"]) for r in phase) / n,
            **(
                index_costs(phase, cell["requests"])
                if cell["job"] in ("text", "join", "bfs")
                else {}
            ),
        }

    def series(name, key):
        return [int(r[key]) for r in samples[name]]

    def resources(name):
        if "worker_times" not in rows[0]:
            return {}
        result = {
            k: median(series(name, k))
            for k in ("storage_bytes", "ctrl_bytes", "overflow_bytes", "spills")
        }
        # A fresh capacity and the remaining source can coexist. Only
        # the destination defines load. Byte counts include both.
        if "source_entries" in rows[0] and cell["job"] != "slice":
            slots = median(series(name, "capacity"))
            result.update(
                capacity=slots,
                load_fraction=cell["entries"] / slots if slots else None,
                source_entries=median(series(name, "source_entries")),
            )
            for key in ("key_bytes", "packed_value_bytes"):
                sizes = series(name, key)
                result[key] = median(sizes) if min(sizes) >= 0 else None
        if samples[name][0]["worker_times"]:
            turns = []
            for r in samples[name]:
                values = [
                    tuple(map(int, pair.split("/")))
                    for pair in r["worker_times"].rstrip("|").split("|")
                ]
                if len(values) != cell["workers"] or any(len(v) != 2 for v in values):
                    raise ValueError(f"missing participant in {file}")
                turns.append(values)
            for col, k in enumerate(("worker_wall_ns", "worker_cpu_ns")):
                result[k] = "|".join(
                    str(median(t[i][col] for t in turns))
                    for i in range(cell["workers"])
                )
        return result

    def slice_info(name):
        if cell["job"] != "slice":
            return {}
        capacities = series(name, "capacity")
        previous = series(name, "initial_capacity")
        sizes = series(name, "bytes")
        allocated = series(name, "initial_bytes")
        return {
            "capacity": median(capacities),
            "initial_capacity": median(previous),
            "initial_bytes": median(allocated),
            "load_fraction": cell["entries"] / median(capacities)
            if min(capacities) > 0
            else None,
            "capacity_changes": sum(a != b for a, b in zip(capacities, previous)),
            "byte_changes": sum(a != b for a, b in zip(sizes, allocated)),
            **{
                key: sum(series(name, key))
                for key in ("minor_faults", "preemptions")
                if samples[name][0][key]
            },
            "settled_late": sum(s > 0 for s in series(name, "steps")),
            **{
                k: median(series(name, k)) if min(series(name, k)) >= 0 else None
                for k in ("key_bytes", "packed_value_bytes")
            },
        }

    def comparisons(arm):
        centers, dispersion = {}, {}
        for ref in strategies:
            ratios = [
                a / b for a, b in zip(series(ref, "wall_ns"), series(arm, "wall_ns"))
            ]
            center = centers["vs_" + ref] = median(ratios)
            dispersion["wins_" + ref] = sum(r > 1 for r in ratios)
            dispersion["mad_" + ref] = median(abs(r / center - 1) for r in ratios)
        return centers | dispersion

    for name in strategies:
        n = cell["requests"]
        wall = series(name, "wall_ns")
        t = median(wall)
        api = {r.get("boost_api") for r in rows if r["strategy"] == name}
        if len(api) != 1:
            raise ValueError(f"{name} changed Boost operations in {file}")
        operation = api.pop()
        yield dict(
            strategy=name,
            **({"boost_api": operation} if operation else {}),
            **realized,
            **(
                {
                    "top_fraction": cell["top"] / n,
                    "scan_ns": median(series(name, "remaining_ns")) / n,
                    "release_ns": median(series(name, "release_ns")) / n,
                    "setup_ns": median(series(name, "setup_ns")) / n,
                }
                if cell["job"] == "group"
                else {}
            ),
            **(
                {"index_build_ns": int(samples[name][0]["setup_ns"])}
                if cell["job"] in ("text", "join", "bfs")
                else {}
            ),
            **(
                {
                    k: int(samples[name][0][k])
                    for k in (
                        "settle_ns",
                        "freeze_ns",
                        "reclaim_ns",
                        "retired_bytes",
                        "setup_cpu_ns",
                    )
                }
                if "freeze_ns" in rows[0]
                else {}
            ),
            **workloads(),
            **phases(name),
            **resources(name),
            **slice_info(name),
            ns=t / n,
            mad=median(abs(x / t - 1) for x in wall),
            cpu_ns=median(series(name, "cpu_ns")) / n,
            launch_ns=median(series(name, "launch_ns")) / n,
            max_start_fraction=max(
                a / b for a, b in zip(series(name, "start_gap_ns"), wall)
            ),
            allocated=median(series(name, "bytes")),
            **(
                {"buffer_bytes": median(series(name, "buffer_bytes"))}
                if "buffer_bytes" in rows[0]
                else {}
            ),
            boxes=median(series(name, "boxes")),
            blocked=median(series(name, "blocked")),
            **(
                {
                    "setup_ns": median(series(name, "setup_ns")) / n,
                    "remaining_ns": median(series(name, "remaining_ns")) / n,
                    "steps": median(series(name, "steps")),
                }
                if cell["job"] in ("build", "slice") or cell["job"] in SERVICE
                else {}
            ),
            **(service_summary(samples[name]) if cell["job"] in SERVICE else {}),
            **(
                {
                    k: median(series(name, k)) / n
                    for k in ("cycles", "instructions", "branches", "branch_misses")
                }
                if cell.get("pmu")
                else {}
            ),
            **comparisons(name),
            **dict(counters(samples[name], metrics)),
        )


def report(rows, out):
    if not rows:
        return
    writer = csv.DictWriter(out, dict.fromkeys(k for r in rows for k in r))
    writer.writeheader()
    writer.writerows(rows)
