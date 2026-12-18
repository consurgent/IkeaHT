#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Reduce the confirmation runs from evaluate.py to the numbers behind the figures."""

import argparse
import csv
import json
import sys
from collections import defaultdict
from pathlib import Path
from statistics import geometric_mean

import survey
from evaluate import RECIPES

# Only nuisance settings vary within a line. Each recipe crosses the
# treatment columns below with worker count on every walk.
PANELS = {
    "build": ("reserve",),
    "group": (),
    "count": ("skew",),
    "lookup": ("entries", "hit"),
    "join": ("select",),
    "graph": ("hops",),
    "text": ("source",),
    "peers": ("task",),
}


def capture(path, recipe):
    manifest = json.loads((path / "manifest.json").read_bytes())
    if (
        manifest["complete"] != 5
        or manifest["planned"] != 5
        or manifest["roles"] != ["confirmation"] * 5
        or manifest["samples"] != RECIPES[recipe].samples
        or manifest["variants"]
    ):
        raise ValueError(f"{path} needs the complete {recipe} confirmation")
    # Check the raw sample hashes and pairing before comparing hosts.
    rows = survey.summarize(path, manifest)
    identity = [(r["walk"], r["cell"], r["trace"], r["strategy"]) for r in rows]
    return (manifest["walks"], identity), rows


def reduce_panel(rows, fields):
    groups = defaultdict(dict)
    for r in rows:
        case = "/".join(str(r[k]) for k in fields)
        group = groups[case, r["workers"], r["strategy"]]
        if r["walk"] in group:
            raise ValueError(f"duplicate treatment in walk {r['walk']}")
        group[r["walk"]] = r

    for (case, workers, arm), group in sorted(groups.items()):
        ref = groups.get((case, workers, "boost"))
        if not ref or set(group) != set(range(5)) or group.keys() != ref.keys():
            raise ValueError(f"missing paired walk for {case} {workers} {arm}")

        def mean(key, rows=group):
            value = geometric_mean(row[key] for row in rows.values())
            return round(value) if key == "allocated" else f"{value:.6g}"

        # Charge index construction once, then the first and all timed passes.
        # Construction and grouping already include setup in each observation.
        amortize = "phase_with_build_ns" in group[0]
        cost = "phase_with_build_ns" if amortize else "ns"
        cpu = "phase_with_build_cpu_ns" if amortize else "cpu_ns"
        spread = [ref[i][cost] / row[cost] for i, row in group.items()]
        yield (
            case,
            workers,
            arm,
            mean(cost),
            mean(cpu),
            mean("allocated"),
            mean("first_with_build_ns") if amortize else "",
            mean("ns") if amortize else "",
            f"{min(spread):.4g}",
            f"{max(spread):.4g}",
        )


def collect(hosts, tag):
    seen = {}
    for host, path in hosts.items():
        found = False
        for recipe, fields in PANELS.items():
            src = path / f"{tag}-{recipe}-check"
            if not src.is_dir():
                continue
            identity, rows = capture(src, recipe)
            if identity != seen.setdefault(recipe, identity):
                raise ValueError(f"{src} has different treatments or inputs")
            found = True
            for line in reduce_panel(rows, fields):
                yield (host, recipe, *line)
        if not found:
            raise ValueError(f"no {tag}-…-check panels under {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "inputs",
        nargs="*",
        metavar="LABEL=DIR",
        help="Run folders, one per host or compiler (default local=runs)",
    )
    parser.add_argument("--tag", default="study", help="Prefix given to evaluate.py")
    args = parser.parse_args()
    hosts = {}
    for item in args.inputs or ["local=runs"]:
        label, _, path = item.partition("=")
        if not path or not label or label in hosts:
            parser.error("supply each unique label once with its runs directory")
        hosts[label] = Path(path)
    lines = list(collect(hosts, args.tag))
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(
        (
            "host",
            "recipe",
            "case",
            "workers",
            "strategy",
            "ns",
            "cpu_ns",
            "bytes",
            "first_ns",
            "warm_ns",
            "low_vs_boost",
            "high_vs_boost",
        )
    )
    out.writerows(lines)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        sys.exit(f"results: {exc}")
