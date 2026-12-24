#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Say where a change makes IkeaHT faster, slower, larger or smaller.

  bench/bench.py                       the working tree against the last commit
  bench/bench.py main                  against another revision or include directory
  bench/bench.py boost                 against the fastest way to use Boost
  bench/bench.py main op=get hit=50    just these workloads

Half the time goes on workloads drawn from the whole space below. The
rest re-measures whatever stood out, on fresh inputs. A second copy of
the old version runs alongside and shows what noise alone can do.
"""

import argparse
import hashlib
import itertools
import math
import os
import random
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from statistics import fmean, stdev

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
CACHE = ROOT / "build/bench"

# Every axis a workload can vary on, in order where there is one. A new
# worry about performance belongs here as a level, where every later
# change will meet it too.
SPACE = {
    "op": ["get", "add", "set", "erase", "mixed", "build", "group", "walk"],
    "entries": ["64..4000", "4000..64000", "64000..1000000", "1000000..6000000"],
    "workers": ["1", "2", "4", "8", "16", "32", "64"],
    "place": ["near", "far"],  # Share a last-level cache, or spread over all of them.
    "keys": ["wide", "dense", "near", "far", "pair"],
    "value": ["0", "1", "2", "8"],  # Bytes in use. Zero is a row number.
    "order": ["shuffle", "linear"],
    "hit": ["0", "5", "25", "50", "75", "95", "100"],
    "member": ["random", "runs", "regular"],
    "hot": ["0", "30"],  # Percent of requests sent to four keys.
    "window": ["1", "64", "4096"],  # Keys per call.
    "reserve": ["0", "25", "100"],  # Percent of the final entries.
    "frozen": ["0", "1"],
}
ORDERED = ["entries", "workers", "value", "hit", "window", "reserve"]
UNCOVERED = (
    "32-bit types, sets, scans, freezing, callbacks that throw, sockets under load"
)
# Some axes leave an operation unchanged. Hold them still.
STILL = {"frozen": "0", "hot": "0", "hit": "100", "member": "random", "value": "2"}
IGNORES = {
    "get": "",
    "add": "frozen",
    "set": "frozen",
    "erase": "frozen hot",
    "mixed": "frozen hot",
    "build": "frozen hot hit member",
    "group": "frozen hot member value",
    "walk": "hot hit member value",
}


def sh(*command, **options):
    done = subprocess.run(
        [str(c) for c in command],
        capture_output=True,
        text=True,
        check=False,
        **options,
    )
    if done.returncode:
        sys.exit(f"{' '.join(map(str, command))}\n{done.stdout}{done.stderr}")
    return done.stdout


class Variant:
    """A probe linked against one version of the headers."""

    def __init__(self, name, args, standard=None):
        self.standard = standard or args.std
        self.name, self.map, self.best = name, "ikeaht", False
        if name == "boost":
            self.map, name = "boost", "."
        if name == ".":
            self.include = ROOT / "include"
        elif (Path(name) / "ikea/ht.hpp").exists():
            self.include = Path(name).resolve()
        else:
            commit = sh("git", "-C", ROOT, "rev-parse", "--verify", name + "^{commit}")
            self.include = CACHE / "include" / commit.strip()
            if not self.include.exists():
                # Two compiler or language comparisons can start together.
                # Publish a revision only once all its headers are present.
                self.include.parent.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(dir=self.include.parent) as tmp:
                    archive = Path(tmp) / "headers.tar"
                    sh(
                        "git",
                        "-C",
                        ROOT,
                        "archive",
                        "-o",
                        archive,
                        commit.strip(),
                        "include",
                    )
                    sh("tar", "xf", archive, "-C", tmp)
                    try:
                        (Path(tmp) / "include").rename(self.include)
                    except OSError:
                        if not self.include.is_dir():
                            raise
        self.headers = sorted(self.include.rglob("*.hpp"))
        self.args = args

    def digest(self):
        h = hashlib.sha256()
        for f in self.headers:
            h.update(f.read_bytes())
        return h.hexdigest()

    def build(self):
        args = self.args
        flags = [
            f"-std=c++{self.standard}",
            "-O3",
            "-DNDEBUG",
            "-pthread",
            *args.flags.split(),
        ]
        compiler = [*args.cxx.split(), *flags]
        boost = ["-isystem", args.boost] if args.boost else []

        def compile(source, include, key):
            key += (HERE / source).read_text() + (HERE / "index.hpp").read_text()
            key += " ".join(compiler) + sh(*args.cxx.split(), "--version")
            out = CACHE / f"{hashlib.sha256(key.encode()).hexdigest()[:16]}.o"
            if not out.exists():
                part = out.with_suffix(f".{os.getpid()}.{source}.o")
                sh(*compiler, *include, "-c", HERE / source, "-o", part)
                part.rename(out)
            return out

        CACHE.mkdir(parents=True, exist_ok=True)
        with ThreadPoolExecutor() as pool:
            objects = list(
                pool.map(
                    lambda job: compile(*job),
                    [
                        ("ikeaht.cpp", ["-I", self.include], self.digest()),
                        ("boost.cpp", boost, str(args.boost)),
                        ("probe.cpp", [], ""),
                    ],
                )
            )
        self.object = objects[0]
        self.probe = CACHE / ("probe-" + "-".join(o.stem[:8] for o in objects))
        if not self.probe.exists():
            part = self.probe.with_suffix(f".{os.getpid()}")
            sh(*compiler, *objects, "-o", part)
            part.rename(self.probe)
        return self

    def ways(self, cell):
        """How to spend the worker budget. More workers are not always faster."""
        found = [cell]
        if cell["workers"] != "1":
            found.append(cell | {"workers": "1"})
            if self.map == "boost" and cell["op"] == "add" and cell["window"] != "1":
                found.append(cell | {"window": "1"})
        return found

    def run(self, cell, seed):
        ways = self.ways(cell) if self.best else [cell]
        return min((self.once(way, seed) for way in ways), key=lambda r: r["ns"])

    def call(self, cell, seed):
        settings = {k: v for k, v in cell.items() if k != "place"}
        cpus = ",".join(map(str, place(int(cell["workers"]), cell["place"])))
        settings |= {"map": self.map, "seed": seed, "cpus": cpus}
        return sh(self.probe, *(f"{k}={v}" for k, v in settings.items())).splitlines()

    def once(self, cell, seed):
        last = self.call(cell, seed)[-1]
        return {k: float(v) for k, v in (p.split("=") for p in last.split())}

    def trace(self, cell, seed):
        lines = self.call(cell, seed)
        return [[int(x) for x in s.split()[1:]] for s in lines if s.startswith("row ")]

    def text(self):
        out = sh("size", "-A", self.object).splitlines()
        return sum(int(line.split()[1]) for line in out if line.startswith(".text"))

    def lines(self):
        code = (h.read_text() for h in self.headers)
        code = (re.sub(r"/\*.*?\*/", "", c, flags=re.DOTALL) for c in code)
        lines = (line.strip() for c in code for line in c.splitlines())
        return sum(1 for line in lines if line and not line.startswith("//"))


def machine():
    """One CPU per core, grouped by the last-level cache they share."""
    if not hasattr(os, "sched_getaffinity"):
        return [list(range(os.cpu_count()))]
    groups, seen = {}, set()
    for cpu in sorted(os.sched_getaffinity(0)):
        base = Path(f"/sys/devices/system/cpu/cpu{cpu}")
        core = (base / "topology/thread_siblings_list").read_text()
        if core not in seen:
            seen.add(core)
            caches = sorted(base.glob("cache/index*/shared_cpu_list"))
            groups.setdefault(caches[-1].read_text() if caches else "", []).append(cpu)
    return list(groups.values())


CORES = machine()
SPACE["workers"] = [w for w in SPACE["workers"] if int(w) <= sum(map(len, CORES))]
SPACE["place"] = SPACE["place"][: len(CORES)]


def place(workers, how):
    if not hasattr(os, "sched_getaffinity"):
        return []
    if how == "near":
        order = [cpu for group in CORES for cpu in group]
    else:
        spread = itertools.zip_longest(*CORES)
        order = [cpu for row in spread for cpu in row if cpu is not None]
    return order[:workers]


class Sampler:
    """Draw workloads so that every level of every axis comes up evenly."""

    def __init__(self, seed):
        self.random, self.decks, self.seed = random.Random(seed), {}, seed * 10000

    def draw(self, space):
        while True:
            cell = {}
            for axis, levels in space.items():
                deck = self.decks.setdefault((axis, *levels), [])
                if not deck:
                    deck += self.random.sample(levels, len(levels))
                cell[axis] = deck.pop()
            still = IGNORES[cell["op"]].split()
            still += ["member"] * (cell["hit"] in ("0", "100"))
            for axis in still:
                cell[axis] = STILL[axis] if len(space[axis]) > 1 else space[axis][0]
            if all(cell[axis] in levels for axis, levels in space.items()):
                self.seed += 1
                return cell, self.seed

    def exact(self, cell):
        """Pick a size at random within its range so no single one is special."""
        low, _, high = cell["entries"].partition("..")
        size = self.random.uniform(math.log(int(low)), math.log(int(high or low)))
        return cell | {"entries": str(round(math.exp(size)))}


def interval(values):
    """The mean and the half-width of its 95% interval."""
    n = len(values)
    if n < 2:
        return fmean(values), math.inf
    t = 1.96 + 2.5 / (n - 1) + 6 / (n - 1) ** 2.5  # Close to Student's quantile.
    return fmean(values), t * stdev(values) / math.sqrt(n)


def show(values):
    mean, half = interval(values)
    low, high = math.exp(mean - half), math.exp(mean + half)
    return f"{math.exp(mean):5.2f}×  [{low:.2f} {high:.2f}]"


def divide(rows, space, field):
    """The cut across one axis that explains most of the variation."""
    middle, best = fmean(r[field] for r in rows), (0, None)
    for axis, levels in space.items():
        if axis in ORDERED:
            sides = [levels[:i] for i in range(1, len(levels))]
        else:
            sides = [
                [level] for level in levels[: len(levels) if len(levels) > 2 else 1]
            ]
        for side in sides:
            part = [r[field] - middle for r in rows if r["cell"][axis] in side]
            a, b = len(part), len(rows) - len(part)
            if min(a, b) >= 4:
                other = [level for level in levels if level not in side]
                gain = sum(part) ** 2 * (1 / a + 1 / b)
                best = max(best, (gain, (axis, side, other)), key=lambda g: g[0])
    return best


def regions(rows, space, field, limit=8):
    """Cut the space where times differ most, but never for less than noise."""
    noise = 2 * divide(rows, space, "noise")[0]
    parts = [(rows, space)]
    while len(parts) < limit:
        cuts = [(*divide(r, s, field), i) for i, (r, s) in enumerate(parts)]
        gain, cut, i = max(cuts, key=lambda c: c[0])
        if gain <= max(noise, 1e-3):
            break
        rows, space = parts.pop(i)
        axis, *sides = cut
        for side in sides:
            part = [r for r in rows if r["cell"][axis] in side]
            ops = [op for op in space["op"] if any(r["cell"]["op"] == op for r in part)]
            parts.append((part, space | {"op": ops} | {axis: side}))
    return sorted(parts, key=lambda p: -abs(fmean(r[field] for r in p[0])))


def survey(args, old, new, space):
    sampler, start = Sampler(args.seed), time.monotonic()
    free = [axis for axis, levels in space.items() if len(levels) > 1]
    fields = {"time": "ns", "cpu": "cpu", "memory": "bytes"}

    def left(share=1.0):
        return share * args.seconds - (time.monotonic() - start)

    def measure(where):
        cell, seed = sampler.draw(where)
        exact = sampler.exact(cell)

        def trial():
            arms = [("old", old), ("same", old), ("new", new)]
            sampler.random.shuffle(arms)
            return {name: v.run(exact, seed) for name, v in arms}

        def logs(got):
            row = {
                k: math.log(got["old"][f] / got["new"][f]) for k, f in fields.items()
            }
            return row | {"noise": math.log(got["old"]["ns"] / got["same"]["ns"])}

        got = trial()
        row = logs(got)
        if max(abs(row["time"]), abs(row["noise"])) > 0.1:
            # Look twice at a surprise. Interference only ever adds time.
            again = trial()
            got = {k: min(got[k], again[k], key=lambda r: r["ns"]) for k in got}
            row = logs(got)
        return row | {"cell": cell, "exact": exact, "seed": seed}

    def repeat(where, most):
        fresh = []
        while left() > 0 and len(fresh) < most:
            fresh.append(measure(where)["time"])
            if len(fresh) >= 6 and interval(fresh)[1] < 0.01:
                break
        return fresh

    def words(where):
        narrow = (f"{a}={','.join(v)}" for a, v in where.items() if v != SPACE[a])
        return " ".join(narrow) or "everything"

    def confirm(where, most):
        if len(fresh := repeat(where, most)) >= 4:
            mean, half = interval(fresh)
            note = "  (unclear)" if abs(mean) < half else ""
            print(f"  {show(fresh)}  {words(where)}{note}", flush=True)

    rows = []
    while left(0.5 if free else 1) > 0:
        rows.append(measure(space))
        if (
            not free
            and len(rows) >= 6
            and interval([r["time"] for r in rows])[1] < 0.01
        ):
            break
    print(
        f"\n{len(rows)} workloads. {new.name} against {old.name}, above 1× is better."
    )
    for field in [*fields, "noise"]:
        print(f"  {field:7}{show([r[field] for r in rows])}")
    if not free:
        return
    print("\ntime by axis")
    for axis in free:
        line = []
        for level in space[axis]:
            if part := [r["time"] for r in rows if r["cell"][axis] == level]:
                line.append(f"{level} {math.exp(fmean(part)):.2f}")
        print(f"  {axis:8}" + "   ".join(line))

    print("\nregions that differ, measured again on fresh inputs")
    parts = regions(rows, space, "time")
    for _, where in parts if len(parts) > 1 else []:
        if left(0.85) > 0:
            confirm(where, 12)
    if len(parts) == 1:
        print("  none beyond the noise")
    print("\nslowest single workloads, measured again on fresh inputs")
    for r in sorted(rows, key=lambda r: r["time"])[:5]:
        if r["time"] < -0.03:
            confirm({a: [v] for a, v in r["exact"].items()}, 8)
    print("\nregions that differ in memory")
    for part, where in regions(rows, space, "memory", 4):
        if abs(fmean(r["memory"] for r in part)) > 0.01:
            print(f"  {show([r['memory'] for r in part])}  {words(where)}")
    print(f"\nNot covered: {UNCOVERED}.")


def parse():
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    p.add_argument("words", nargs="*", metavar="BASE or axis=level,level")
    p.add_argument("--seconds", type=float, default=60, help="time limit (default 60)")
    p.add_argument("--seed", type=int, default=random.SystemRandom().randrange(2000))
    p.add_argument("--cxx", default=os.getenv("CXX", "c++"))
    p.add_argument(
        "--std",
        choices=["17", "20", "23"],
        default="20",
        help="C++ standard for both versions (default 20)",
    )
    p.add_argument(
        "--base-std",
        choices=["17", "20", "23"],
        help="override --std for the old version only",
    )
    p.add_argument("--flags", default="-march=native")
    p.add_argument("--boost", default=os.getenv("BOOST"), help="Boost 1.90 headers")
    args = p.parse_args()
    space, names = dict(SPACE), []
    for word in args.words:
        axis, given, levels = word.partition("=")
        if given and axis in space:
            space[axis] = levels.split(",")
        elif given:
            p.error(f"unknown axis {axis}. The axes are {', '.join(space)}")
        else:
            names.append(word)
    if len(names) > 2:
        p.error("name at most two versions, the old one first")
    return args, names, space


def main():
    args, names, space = parse()
    old = Variant(names[0] if names else "HEAD", args, args.base_std).build()
    new = Variant(names[1] if len(names) > 1 else ".", args).build()
    # Between different maps, let each use its budget in its own best way.
    old.best = new.best = old.map != new.map
    print(f"{'':12}{'C++':>5}{'code lines':>11}{'.text':>9}")
    for v in (old, new):
        if v.map == "ikeaht":
            print(f"{v.name[:12]:12}{v.standard:>5}{v.lines():11,}{v.text():9,}")
    if old.probe == new.probe and old.map == new.map:
        print("The two versions have the same headers.")
    survey(args, old, new, space)


if __name__ == "__main__":
    main()
