#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Draw paired walks or replay a capture. Use --plan to inspect exact cases."""

import argparse
import hashlib
import json
import math
import os
import platform
import secrets
import subprocess as sp
import sys
import time
from pathlib import Path

import compare
import discover
import machine
from observations import estimates, report
from walks import (
    APPLICATIONS,
    AXES,
    CONTROLS,
    EXTRA,
    PEERS,
    SERVICE,
    arms,
    cpu_count,
    plan,
)

ROOT = Path(__file__).resolve().parents[1]
RUNS = ROOT / "runs"


def parse():
    p = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawTextHelpFormatter,
        epilog="Available axes and defaults\n"
        + "\n".join(f"{k}={','.join(map(str, v))}" for k, v in AXES.items())
        + "\nJobs: "
        + ", ".join(CONTROLS),
    )
    p.add_argument("name", help="New name under runs/, or saved run for --report")
    p.add_argument(
        "bounds",
        nargs="*",
        metavar="AXIS=VALUES",
        help="Comma separated choices or grids like 8..256*2 and 0..100+5",
    )
    p.add_argument(
        "--binary",
        type=Path,
        help="Use a different executable or a directory of drivers",
    )
    p.add_argument(
        "--build",
        metavar="NAME=PATH",
        action="append",
        default=[],
        help="Cross named executables or build directories in each walk",
    )
    p.add_argument(
        "--cpus",
        help="Pin workers in this CPU order. Otherwise use placement=compact,spread,siblings,number",
    )
    p.add_argument(
        "--data",
        action="append",
        default=[],
        metavar="NAME=TRAIN,TEST",
        help="One file for grouping, a pair otherwise. Replay verifies the file hashes.",
    )
    p.add_argument(
        "--seed", type=int, help="Draw seed. New by default, stored in the manifest"
    )
    p.add_argument(
        "--anchor",
        help="Track cumulative changes against this saved run as well as the latest match",
    )
    p.add_argument("--walks", type=int, default=3)
    p.add_argument(
        "--balance",
        action="store_true",
        help="Shuffle complete rounds of each uncrossed axis across walks",
    )
    p.add_argument(
        "--cross",
        default="workers",
        help="Axes varied within each walk, with the other inputs fixed",
    )
    p.add_argument(
        "--samples",
        type=int,
        help="Paired rotations after warm-up (default 5, inherited on replay)",
    )
    p.add_argument("--arms", help="Comma separated strategies in the driver")
    p.add_argument(
        "--follow",
        metavar="AXIS",
        help="Probe selected numeric levels, keeping crossed controls together",
    )
    p.add_argument(
        "--goal",
        choices=["balanced", "change", "speed", "even"],
        default="balanced",
        help="Combine change and exploration, follow changes, refine fast regions or space probes evenly",
    )
    p.add_argument(
        "--points",
        type=int,
        default=7,
        help="Maximum distinct levels of --follow per walk",
    )
    p.add_argument("--focus", help="Decide where to probe using this strategy")
    p.add_argument(
        "--contrast",
        metavar="A,B",
        help="Use only this pair of named builds to drive --follow",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=600,
        help="Seconds allowed for one complete cell",
    )
    p.add_argument(
        "--seconds", type=float, help="Stop at a completed walk. One walk always runs"
    )
    p.add_argument("--replay", help="Reuse complete walks from this run")
    p.add_argument(
        "--confirm",
        action="store_true",
        help="Redraw only placement and input seeds for the complete replay",
    )
    p.add_argument(
        "--fresh",
        type=float,
        default=0.2,
        help="Fraction of replay walks to replace. 0 for exact replay",
    )
    p.add_argument(
        "--exact", type=Path, help="JSON list of complete case dictionaries with seed"
    )
    p.add_argument(
        "--report",
        action="store_true",
        help="Verify raw files and regenerate summary to stdout",
    )
    p.add_argument(
        "--plan",
        action="store_true",
        help="Print walks as JSON. With --follow, show all candidates",
    )
    a = p.parse_intermixed_args()
    if (
        a.walks < 1
        or not (math.isfinite(a.timeout) and a.timeout > 0)
        or a.points < 2
        or (a.samples is not None and a.samples < 1)
        or not 0 <= a.fresh <= 1
        or (a.seconds is not None and not (math.isfinite(a.seconds) and a.seconds > 0))
    ):
        p.error("invalid budget")
    if a.report and (a.plan or a.replay or a.exact or a.bounds):
        p.error("--report takes a saved run name without a new design")
    if a.focus and not a.follow:
        p.error("--focus requires --follow")
    if a.replay and (a.exact or a.bounds or a.follow):
        p.error("a replay uses the original axes")
    if a.confirm and not a.replay:
        p.error("--confirm requires --replay")
    if a.balance and (a.exact or a.replay):
        p.error("balance is part of the original walk design")
    if a.contrast and (not a.follow or a.goal not in {"balanced", "change"}):
        p.error("--contrast requires --follow with a balanced or change objective")
    if a.exact and (a.bounds or a.follow):
        p.error("--exact already specifies each cell")
    if a.arms:
        names = a.arms.split(",")
        if not all(names) or len(set(names)) != len(names):
            p.error("use distinct nonempty strategy names")
    a.builds = {}
    for pair in a.build:
        name, sep, path = pair.partition("=")
        if (
            not name
            or not path
            or not sep
            or name in a.builds
            or a.binary
            or not name.replace("-", "_").isidentifier()
        ):
            p.error("use distinct --build NAME=PATH choices or a single --binary")
        a.builds[name] = Path(path)
    if a.cpus is not None:
        tokens = a.cpus.split(",")
        if not all(c.isascii() and c.isdecimal() for c in tokens):
            p.error("--cpus needs comma-separated CPU numbers")
        a.cpus = list(map(int, tokens))
        if len(set(a.cpus)) != len(a.cpus):
            p.error("--cpus needs distinct CPU numbers")
    if a.samples is None and not a.replay:
        a.samples = 5
    a.controls = CONTROLS
    return a


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def folder(name):
    if not name or Path(name).name != name or name in (".", ".."):
        raise ValueError("use a single run name")
    return RUNS / name


def save(path, data):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(data, indent=2) + "\n")
    tmp.replace(path)


def driver_cell(c):
    return {k: v for k, v in c.items() if k not in EXTRA}


def starts(walks, seed, prior):
    """Balance who builds and warms first. Keep crossed cells and replays paired."""
    earlier = prior.get("starts", {})
    offsets = {str(c["seed"]): 0 for g in prior.get("walks", []) for c in g}
    offsets.update(earlier)
    return {
        str(c["seed"]): offsets.get(str(c["seed"]), seed + w)
        for w, g in enumerate(walks)
        for c in g
    }


def participants(m, c):
    names = arms(c, m["arms"], m["controls"])
    i = m.get("starts", {}).get(str(c["seed"]), 0) % len(names)
    return names[i:] + names[:i]


def observations(path, m, c, cpus, metrics=()):
    metadata = machine.coordinate(m["topology"], cpus)
    strategies = participants(m, c)
    for r in estimates(path, driver_cell(c), strategies, m["samples"], metrics):
        for level in ("l2", "l3"):
            capacity = metadata.get(level + "_bytes")
            if capacity and r.get("storage_bytes"):
                r["ctrl_" + level] = r["ctrl_bytes"] / capacity
                r["storage_" + level] = r["storage_bytes"] / capacity
        yield c | r | metadata


def summarize(root, m, metrics=()):
    rows = []
    for w, walk in enumerate(m["walks"][: m["complete"]]):
        for i, c in enumerate(walk):
            name = f"w{w:04d}-{i:03d}.csv"
            f = root / name
            if digest(f) != m["files"][name]:
                raise ValueError(f"checksum mismatch in {f}")
            for row in observations(f, m, c, m.get("pins", {}).get(name), metrics):
                rows.append(dict(walk=w, cell=i, **row))
    return rows


def datasets(data, walks, prior):
    # A rotating draw can skip an input, then want it again. Keep its
    # location and any known digest without reading it on idle rotations.
    sources = prior.get("idle_inputs", {}) | prior.get("datasets", {})
    supplied = set()
    for arg in data:
        name, sep, values = arg.partition("=")
        paths = values.split(",")
        if not sep or not name or name in supplied or name == "demo" or not all(paths):
            raise ValueError("use NAME=FILE or NAME=TRAIN,TEST per file-backed dataset")
        supplied.add(name)
        refs = sources.get(name, [{} for _ in paths])
        if len(refs) != len(paths):
            raise ValueError(f"dataset {name} has changed file count")
        sources[name] = [
            ref | {"path": str(Path(p).resolve())}
            for p, ref in zip(paths, refs, strict=True)
        ]

    wanted = {}
    for group in walks:
        for cell in group:
            name = cell.get("dataset", "demo")
            if name != "demo":
                wanted.setdefault(name, set()).add(cell["job"])

    measured = {}
    for name, kinds in sorted(wanted.items()):
        refs = sources.pop(name, [])
        if len(refs) != (1 if kinds == {"group"} else 2) or (
            "group" in kinds and len(kinds) > 1
        ):
            raise ValueError(
                f"expected --data {name}=FILE for grouping or --data {name}=TRAIN,TEST for other jobs"
            )
        measured[name] = []
        for ref in refs:
            path = Path(ref["path"]).resolve(strict=True)
            actual = digest(path)
            if ref.get("sha256", actual) != actual:
                raise ValueError(f"dataset {name} has changed")
            measured[name].append({"path": str(path), "sha256": actual})
    return measured, sources


def key(c):
    return c.get("variant", "") + "/" + c["job"]


def driver(job, path, peers=False):
    """Resolve the current executable by default. Keep named builds explicit."""
    if job == "slice":
        name = "peers" if peers else "slice"
    elif job in APPLICATIONS:
        name = "applications"
    elif job in SERVICE:
        name = "service"
    else:
        name = "ownership"
    if path is not None:
        return path / name if path.is_dir() else path
    return ROOT / "build" / "benchmark" / name


def drivers(a, walks):
    paths = {}
    peers = any(k in PEERS for k in (a.arms or "").split(","))
    for c in (c for g in walks for c in g):
        if key(c) in paths:
            continue
        override = a.builds[c["variant"]] if "variant" in c else a.binary
        path = driver(c["job"], override, peers)
        if not path.is_file() or not os.access(path, os.X_OK):
            hint = "run make peers" if peers else "run make benchmark"
            if override:
                hint = "check the supplied path"
            raise ValueError(f"{c['job']} needs executable {path}, {hint}")
        paths[key(c)] = path.resolve(strict=True)
    return paths


def launch(m, c, binary, checksum, path, pins, timeout):
    args = [f"{k}={v}" for k, v in driver_cell(c).items()] + [
        f"reps={m['samples']}",
        "strategies=" + ",".join(participants(m, c)),
    ]
    if pins:
        args.append("cpus=" + ",".join(map(str, pins)))
    if digest(binary) != checksum:
        raise ValueError(f"binary changed during measurement {binary}")
    env = os.environ.copy()
    if c.get("dataset") in m["datasets"]:
        files = m["datasets"][c["dataset"]]
        env["IKEA_HT_TRAIN"] = files[0]["path"]
        if len(files) > 1:
            env["IKEA_HT_TEST"] = files[1]["path"]
    with path.open("w") as obs:
        sp.run([binary, *args], stdout=obs, check=True, timeout=timeout, env=env)
    rows = list(observations(path, m, c, pins))
    m["files"][path.name] = digest(path)
    m["pins"][path.name] = pins
    return rows


def history(m, root, rows, requested=None):
    """Use the immediate replay, a stable anchor and the latest matching capture."""
    last = m["parent"]
    if not last:
        # Seed reuse outside --replay is common during development.
        # Avoid searching the archive for every independently drawn cell.
        seeds = {c["seed"] for g in m["walks"] for c in g}
        recent = sorted(
            RUNS.glob("*/manifest.json"),
            key=lambda path: path.stat().st_mtime,
            reverse=True,
        )
        for path in recent:
            if path.parent == root:
                continue
            old = json.loads(path.read_text())
            if old.get("topology") != m["topology"] or old.get("host") != m["host"]:
                continue
            if any(
                c["seed"] in seeds for g in old["walks"][: old["complete"]] for c in g
            ):
                last = path.parent.name
                break
    anchor = requested
    if not anchor and last:
        anchor = (
            json.loads((folder(last) / "manifest.json").read_text()).get("anchor")
            or last
        )
    m["anchor"] = anchor
    deltas = compare.within(m, rows)
    for name in dict.fromkeys([last, anchor]):
        if not name or name == root.name:
            continue
        path = folder(name)
        if not (path / "manifest.json").exists() and name != requested:
            print(f"missing historical capture {name}", file=sys.stderr)
            continue
        old = json.loads((path / "manifest.json").read_text())
        if old.get("controls") != m["controls"]:
            print(f"skip {name} with different comparison controls", file=sys.stderr)
            continue
        if (
            old.get("host") != m["host"]
            or old.get("topology", m["topology"]) != m["topology"]
        ):
            print(f"skip {name} on different hardware or host", file=sys.stderr)
            continue
        shifts = compare.contrast(m, rows, old, summarize(path, old), name)
        print(f"{name} matched {len(shifts)} of {len(rows)} strategy rows")
        deltas += shifts
    if not deltas:
        return
    with (root / "changes.csv").open("w") as out:
        report(compare.prioritize(deltas), out)
    candidates = compare.followup(m, deltas)
    if candidates:
        save(root / "recheck.json", candidates)
        print(
            f"{len(candidates)} coordinates to recheck, including controls and noise. See changes.csv"
        )


def run(a):
    root = folder(a.name)
    manifest = root / "manifest.json"
    if a.report:
        report(summarize(root, json.loads(manifest.read_text())), sys.stdout)
        return
    seed = a.seed if a.seed is not None else secrets.randbits(64)
    spec, walks, roles = plan(a, seed, folder)
    if a.cpus and any("placement" in c for g in walks for c in g):
        raise ValueError("--cpus and the placement axis both specify pinning")
    if a.plan:
        print(json.dumps(walks, indent=2))
        return
    binaries = drivers(a, walks)
    fingerprints = {k: digest(p) for k, p in binaries.items()}
    topology = machine.machine()
    # Resolve placements and validate each distinct support before
    # timing so a missing CPU cannot silently shorten a comparison.
    masks = {}
    for g in walks:
        for c in g:
            coord = c.get("placement"), cpu_count(c), c["job"], c.get("pmu")
            if coord not in masks:
                masks[coord] = machine.choose(topology, c, a.cpus)
    previous = set()
    prior = {}
    if a.replay:
        prior = json.loads((folder(a.replay) / "manifest.json").read_text())
        previous.update(prior.get("previous_seeds", []))
        previous.update(
            c["seed"] for g in prior["walks"][: prior["complete"]] for c in g
        )
    sources, idle = datasets(a.data, walks, prior)
    m = {
        "seed": seed,
        "design": spec,
        "walks": [],
        "planned": len(walks),
        "roles": roles,
        "variants": list(a.builds),
        "parent": a.replay,
        "previous_seeds": sorted(previous),
        "coverage": [],
        "complete": 0,
        "samples": a.samples,
        "arms": a.arms,
        "starts": starts(walks, seed, prior),
        "controls": a.controls,
        "drivers": {k: str(v) for k, v in binaries.items()},
        "binary": next(iter(fingerprints.values()))
        if len(set(fingerprints.values())) == 1
        else fingerprints,
        "datasets": sources,
        "host": platform.uname()._asdict(),
        "topology": json.loads(json.dumps(topology)),
        "pins": {},
        "cpu_order": a.cpus,
        "command": sys.argv,
        "files": {},
        "cell_seconds": {},
        "revision": sp.check_output(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True
        ).strip()
        if (ROOT / ".git").exists()
        else None,
        "dirty": bool(sp.check_output(["git", "status", "--porcelain"], cwd=ROOT))
        if (ROOT / ".git").exists()
        else None,
        "start": time.time(),
    }
    if idle:
        m["idle_inputs"] = idle
    root.mkdir(parents=True)
    save(manifest, m)
    start = time.monotonic()
    for w, (walk, role) in enumerate(zip(walks, roles)):
        if w and a.seconds and time.monotonic() - start >= a.seconds:
            break
        visited = []

        def measure(c, w=w, walk=walk, visited=visited):
            name = f"w{w:04d}-{len(visited):03d}.csv"
            idx = key(c)
            pins = masks[c.get("placement"), cpu_count(c), c["job"], c.get("pmu")]
            start_cell = time.monotonic()
            try:
                rows = launch(
                    m, c, binaries[idx], fingerprints[idx], root / name, pins, a.timeout
                )
            except (ValueError, OSError, sp.SubprocessError, KeyboardInterrupt) as e:
                m["interrupted"] = {
                    "file": name,
                    "error": str(e),
                    "cell": c,
                    "visited": visited,
                    "planned": walk,
                }
                save(manifest, m)
                raise
            m["cell_seconds"][name] = time.monotonic() - start_cell
            visited.append(c)
            return rows

        coverage = {"offered_cells": len(walk)}
        if role in {"draw", "fresh"} and spec.get("search"):
            coverage.update(discover.follow(walk, spec, measure))
        else:
            for c in walk:
                measure(c)
        m["walks"].append(visited)
        m["coverage"].append(coverage)
        m["complete"] = w + 1
        m["elapsed"] = time.monotonic() - start
        save(manifest, m)
        print(
            f"{w + 1}/{len(walks)} walks, {len(m['files'])} cells, {m['elapsed']:.2f} s",
            flush=True,
        )
    rows = summarize(root, m)
    with (root / "summary.csv").open("w") as out:
        report(rows, out)
    history(m, root, rows, a.anchor)
    save(manifest, m)


if __name__ == "__main__":
    try:
        run(parse())
    except (ValueError, OSError, sp.SubprocessError) as e:
        sys.exit(f"survey: {e}")
