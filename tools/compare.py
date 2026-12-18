# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Match immutable inputs. Report changes for investigation, with controls."""

from collections import defaultdict
from math import log
from statistics import median


def coordinates(m, r):
    return m["walks"][r["walk"]][r["cell"]]


def identity(m, r, variants=False):
    c = coordinates(m, r)
    data = tuple(x["sha256"] for x in m.get("datasets", {}).get(c.get("dataset"), []))
    settings = tuple(
        sorted((k, v) for k, v in c.items() if not (variants and k == "variant"))
    )
    return (
        settings,
        data,
        r["cpus"],
        r.get("trace"),
        r.get("oracle"),
        r["strategy"],
        r.get("boost_api"),
        r.get("build_call"),
    )


def movement(x, y):
    # Report factors as new cost / reference cost throughout. Keep
    # control movement visible. Shared system noise can dominate a cell.
    noise = max(0.09, 3 * (x["mad"] + y["mad"]))
    costs = {
        k: y[k] / x[k]
        for k in (
            "ns",
            "cpu_ns",
            "phase_ns",
            "allocated",
            "index_build_ns",
            "setup_ns",
            "peak_factor",
            "peak_to_storage",
            "instructions",
            "cycles",
            "maintenance_max_ns",
            "progress_max_ns",
            "submit_max_ns",
        )
        if x.get(k) and y.get(k)
    }
    flags = []
    for k, ratio in costs.items():
        limit = noise
        if k in {"index_build_ns", "setup_ns"} or k.endswith("max_ns"):
            limit = max(0.40, noise)
        elif k in {"allocated", "peak_factor", "peak_to_storage", "instructions"}:
            limit = 0.05
        if abs(log(ratio)) > limit:
            flags.append(k)
    for k in (
        "maintenance_over200",
        "progress_over200",
        "submit_over200",
        "close_over200",
        "remaining_ns",
    ):
        if k in x and k in y and bool(x[k]) != bool(y[k]):
            flags.append(k)
    return costs, flags, noise


def contrast(m, rows, baseline, previous, source, variants=False):
    index = defaultdict(list)
    for x in previous:
        index[identity(baseline, x, variants)].append(x)
    pairs = defaultdict(list)
    for y in rows:
        matches = index.get(identity(m, y, variants), [])
        if len(matches) == 1:
            pairs[(y["walk"], y["cell"])].append((matches[0], y))
    changes = []
    for cell, arms in pairs.items():
        for x, y in arms:
            costs, flags, noise = movement(x, y)
            others = [b["ns"] / a["ns"] for a, b in arms if b is not y]
            relative = costs["ns"] / median(others) if others else None
            if (
                relative
                and len(others) > 1
                and abs(log(relative)) > noise
                and abs(log(costs["ns"])) > noise / 2
            ):
                flags.append("relative")
            score = max([abs(log(costs[k])) for k in flags if k in costs] + [0])
            event = any(k.endswith("over200") for k in flags)
            if "relative" in flags:
                score = max(score, abs(log(relative)))
            # Isolated maxima and similar movements in multiple controls
            # belong in diagnostics even without a plausible code effect.
            if not any(
                k in flags
                for k in (
                    "relative",
                    "allocated",
                    "peak_factor",
                    "peak_to_storage",
                    "instructions",
                )
            ):
                if relative is not None and abs(log(relative)) < noise:
                    score *= 0.25
                if "ns" not in flags:
                    score *= 0.25
            changes.append(
                {
                    "reference": source,
                    "walk": cell[0],
                    "cell": cell[1],
                    "strategy": y["strategy"],
                    "variant": y.get("variant", ""),
                    "prior_walk": x["walk"],
                    "prior_cell": x["cell"],
                    "flags": " ".join(flags),
                    "priority": max(score, 0.1 if event else 0),
                    "old_ns": x["ns"],
                    "new_ns": y["ns"],
                    "control_adjusted": relative,
                    "old_mad": x["mad"],
                    "new_mad": y["mad"],
                    **{k + "_factor": value for k, value in costs.items()},
                    **coordinates(m, y),
                }
            )
    return changes


def within(m, rows):
    variants = m.get("variants", [])
    if len(variants) < 2:
        return []
    ref = variants[0]
    prior = [r for r in rows if r.get("variant") == ref]
    current = [r for r in rows if r.get("variant") and r["variant"] != ref]
    return contrast(m, current, m, prior, "variant " + ref, True)


def prioritize(changes):
    def rank(r):
        return (-r["priority"], r["walk"], r["cell"], r["strategy"])

    return sorted(changes, key=rank)


def followup(m, changes):
    # Keep every crossed variant of the nominated coordinate together.
    seen = set()
    wanted = []
    for x in prioritize(changes):
        if not x["flags"]:
            continue
        w = x["walk"]
        row = coordinates(m, x)
        coords = {k: v for k, v in row.items() if k != "variant"}
        key = (w, tuple(sorted(coords.items())))
        if key in seen:
            continue
        seen.add(key)
        wanted.append(
            [c for c in m["walks"][w] if all(c.get(k) == v for k, v in coords.items())]
        )
    return wanted
