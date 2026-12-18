#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Run a named comparison from the performance guide. Try 'quick' first."""

import argparse
import csv
import hashlib
import random
import shlex
import struct
import subprocess as sp
import sys
import tempfile
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

import survey
from columns import expected_columns

BUILD = survey.ROOT / "build"
INPUT = BUILD / "workloads"
IDS = "683299,741761,800223,856777,913513"
ENTRIES = "290129,533257,899993,1313933,2031031"
TEAM = "workers=1,2,4,8 width=128 window=2048"
PAIR = "workers=1,8 width=128 window=2048"
PEERS = "ikeaht,boost,abseil,f14,abseil_prefetch,f14_prefetch"


@dataclass(frozen=True)
class Recipe:
    seed: int
    samples: int
    split: str
    settings: str
    data: str = ""

    def design(self):
        return [*self.settings.split(), "--cross", self.split, "--balance"]


RECIPES = {
    "quick": Recipe(
        573179,
        4,
        "workers",
        "job=group workers=1,2 requests=181011,256243 width=128 window=2048 "
        "order=recorded labels=mixed reserve=70",
        "events",
    ),
    "group": Recipe(
        560729,
        6,
        "workers",
        f"job=group {TEAM} requests={IDS} order=recorded labels=mixed reserve=32",
        "events",
    ),
    "build": Recipe(
        405679,
        6,
        "workers,reserve",
        f"job=build {TEAM} entries={ENTRIES} "
        "reserve=25,100 domain=spaced,wide value_bytes=2,8 order=shuffle",
    ),
    "count": Recipe(
        603419,
        6,
        "workers,skew",
        f"job=count {PAIR} entries={ENTRIES} "
        "requests=1301491 hot=4 skew=0,30 domain=wide value_bytes=5",
    ),
    "lookup": Recipe(
        635891,
        4,
        "workers,entries,hit",
        f"job=read {TEAM} "
        "entries=52127,2800417 requests=860117 stream=independent hit=5,95 "
        "domain=wide value_bytes=2",
    ),
    "join": Recipe(
        313937,
        5,
        "workers,select",
        f"job=join {PAIR} requests={IDS} select=7,100 order=recorded labels=mixed",
        "amounts",
    ),
    "graph": Recipe(
        363371, 5, "workers,hops", f"job=bfs {PAIR} hops=3,0 root=hub labels=mixed"
    ),
    "text": Recipe(
        457867,
        5,
        "workers,source",
        f"job=text {PAIR} source=heldout,excerpt "
        "record_bytes=1024 documents=933,1411,1997 passages=397,513 noise=0,3 "
        "normalize=during",
        "prose",
    ),
    "growth": Recipe(
        852133,
        3,
        "workers,reserve",
        f"job=growth entries={ENTRIES} "
        "workers=1,8 reserve=25,100 domain=wide value_bytes=8 width=128 window=256 order=shuffle",
    ),
    # One walk spans both clocks. The service client measures each return
    # to the caller. The ordinary build client times the whole operation.
    "pauses": Recipe(
        931879,
        3,
        "job,reserve,window",
        "job=growth,build workers=1 entries=2097152 order=shuffle domain=wide "
        "value_bytes=8 probes=256 window=1,64,256 reserve=0,100",
    ),
    # Stop on either side of the final half-step and the native rehash.
    "settlement": Recipe(
        813031,
        3,
        "entries",
        "job=growth workers=1 entries=1703936,1704192,1708032,1720320,2097152 "
        "order=shuffle domain=wide value_bytes=8 probes=256 window=64 reserve=0",
    ),
    "queued": Recipe(
        418573,
        4,
        "workers,entries,hit,window",
        "job=read workers=1,8 width=128 probes=256 entries=52127,2800417 "
        "requests=860117 stream=independent hit=5,95 domain=wide value_bytes=2 window=1,2048",
    ),
    "capacity": Recipe(
        358061,
        1,
        "entries,workers,reserve,domain,value_bytes",
        f"job=growth {PAIR} order=shuffle domain=spaced,wide value_bytes=2,8 "
        "entries=52127,93757,189811,332059,527321,934401,1531231,2800417 reserve=0,100",
    ),
    "readers": Recipe(
        483313,
        2,
        "origin",
        "job=freeze entries=52127 workers=8 origin=1,2,4,8 reserve=100 "
        "domain=wide value_bytes=2 order=linear --arms readers",
    ),
    "records": Recipe(
        611897,
        3,
        "workers,dataset",
        f"job=group {PAIR} requests=2500000 order=recorded labels=original reserve=0",
        "columns",
    ),
    "peers": Recipe(
        752077,
        6,
        "task",
        f"job=slice task=read,increment,assign,mixed "
        f"entries={ENTRIES} requests=811953 hit=0,5,50,95,100 domain=spaced,wide "
        f"order=shuffle value_bytes=2,8 window=2048 --arms {PEERS}",
    ),
    "adaptive": Recipe(
        572731,
        4,
        "window",
        "job=slice task=read hit=0..100+5 "
        "entries=37771,144089,368777,710713,1071533 requests=357047 "
        "domain=wide,spaced value_bytes=2,8 window=1,2039 pattern=random,periodic "
        "probes=256 --follow hit --focus ikeaht --points 5",
    ),
}

BOOKS = {
    "pg100": "c8d1fa979f7b4e2230a43924f375e2c2fd95a7d1b715e6609bc9a6be9c33f344",
    "pg2701": "b0413391e9c99d879d9a71965340f1f554e1749ca363045ee1683c5cd748aaee",
}


def book(folder, name, digest):
    source = folder / (name + ".body")
    if source.is_file():
        body = source.read_bytes()
    else:
        try:
            text = source.with_suffix(".txt").read_bytes()
        except FileNotFoundError as e:
            raise ValueError(
                "text needs pg100 and pg2701. Pass --books DIR. See bench/Reproduce.md"
            ) from e
        first = (
            text.index(b"\n", text.index(b"*** START OF THE PROJECT GUTENBERG EBOOK"))
            + 1
        )
        body = text[
            first : text.index(b"*** END OF THE PROJECT GUTENBERG EBOOK", first)
        ]
    if hashlib.sha256(body).hexdigest() != digest:
        raise ValueError(
            f"{name} has a different edition or line endings. See bench/Reproduce.md"
        )
    path = INPUT / (name + ".body")
    path.write_bytes(body)
    return path


def prepare(dataset, books, show=False, columns=None):
    if not dataset:
        return []
    if dataset == "columns":
        names = expected_columns()
        flags = []
        for name, digest in names.items():
            path = columns / (name + ".u64")
            if not show and (not path.is_file() or survey.digest(path) != digest):
                raise ValueError(
                    f"expected the verified column {path}. See bench/Inputs.md#prepare-a-column"
                )
            flags.extend(["--data", f"{name}={path}"])
        return ["dataset=" + ",".join(names), *flags]
    if not show:
        INPUT.mkdir(exist_ok=True, parents=True)
    if dataset == "prose":
        files = [
            INPUT / (name + ".body") if show else book(books, name, digest)
            for name, digest in BOOKS.items()
        ]
    else:
        events = INPUT / "customers.u64"
        if not show:
            rng = random.Random(971411)
            with events.open("wb") as out:
                for _ in range(1 << 20):
                    out.write(struct.pack("<Q", rng.getrandbits(18)))
        files = [events]
        if dataset == "amounts":
            amounts = INPUT / "amounts.u64"
            if not show:
                with amounts.open("wb") as out:
                    for i in range(229376):
                        out.write(struct.pack("<QQ", i, 1 + i % 1097))
            files.insert(0, amounts)
    return ["dataset=" + dataset, "--data", dataset + "=" + ",".join(map(str, files))]


def fetch_boost():
    """Only invoked by explicit request. Verify the archive before extraction."""
    version = "boost_1_90_0"
    target = BUILD / version
    if not target.is_dir():
        BUILD.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=BUILD) as folder:
            tar = Path(folder) / (version + ".tar.bz2")
            url = "https://archives.boost.io/release/1.90.0/source/" + tar.name
            sp.run(["curl", "-fLsS", "--retry", "3", "-o", tar, url], check=True)
            if (
                survey.digest(tar)
                != "49551aff3b22cbc5c5a9ed3dbc92f0e23ea50a0f7325b0d198b705e8ee3fc305"
            ):
                raise ValueError("unexpected Boost archive checksum")
            sp.run(["tar", "xjf", tar, "-C", folder, version + "/boost"], check=True)
            (Path(folder) / version).rename(target)
    return target


def quick(path):
    print("\nEvents  Workers  Map             ms   CPU ms  M events/s   MiB")
    with path.open() as f:
        for r in sorted(
            csv.DictReader(f),
            key=lambda x: (int(x["requests"]), int(x["workers"]), x["strategy"]),
        ):
            n = int(r["requests"])
            t = float(r["ns"])
            print(
                f"{n:6}  {r['workers']:>7}  {r['strategy']:<9} {t * n / 1e6:7.2f}"
                f" {float(r['cpu_ns']) * n / 1e6:8.2f} {1000 / t:11.1f} {float(r['allocated']) / 2**20:6.2f}"
            )
    print(
        "Elapsed and summed CPU time include grouping, output and disposal.\n"
        "MiB counts live table and worker allocations before disposal. "
        "Two traces are a quick check."
    )


def run(args, name):
    recipe = RECIPES[name]
    tag = args.tag + "-" + name
    if args.inputs_only:
        for flag in prepare(recipe.data, args.books, columns=args.columns)[2::2]:
            print(flag)
        return
    if args.show:
        unit = "rotation" if recipe.samples == 1 else "rotations"
        print(f"# {name} · {recipe.samples} timed {unit} per cell")
        if recipe.data and recipe.data != "columns":
            print(
                shlex.join(
                    [
                        sys.executable,
                        "tools/evaluate.py",
                        name,
                        "--inputs-only",
                        "--books",
                        str(args.books),
                    ]
                )
            )
    data = prepare(recipe.data, args.books, args.show, args.columns)
    jobs = recipe.settings.split()[0].removeprefix("job=").split(",")
    trajectory = (args.binary or BUILD / "benchmark") / "trajectory"
    memory = name == "pauses" or (name == "records" and sys.platform == "linux")
    if args.binary is None and not args.show:
        cmd = ["make", "-j4"]
        for job in jobs:
            driver = survey.driver(job, None, name == "peers")
            cmd.append(str(driver.relative_to(survey.ROOT)))
        if memory:
            cmd.append(str(trajectory.relative_to(survey.ROOT)))
        if args.fetch_boost:
            cmd.append(f"BOOST={fetch_boost()}")
        sp.run(cmd, check=True, cwd=survey.ROOT)

    def invoke(tool, *params):
        command = [sys.executable, f"tools/{tool}.py", *map(str, params)]
        if args.show:
            print(shlex.join(command))
        else:
            sp.run(command, cwd=survey.ROOT, check=True)

    def draw(label, seed, *extra):
        binary = ["--binary", args.binary] if args.binary else []
        invoke(
            "survey",
            label,
            *extra,
            "--seed",
            seed,
            "--samples",
            recipe.samples,
            *binary,
        )
        return label

    base = draw(
        tag,
        recipe.seed,
        *recipe.design(),
        "--walks",
        2 if name == "quick" else 5,
        *data,
    )
    if name == "quick":
        if not args.show:
            quick(survey.folder(base) / "summary.csv")
    else:
        if name == "adaptive":
            base = draw(tag + "-again", 317831, "--replay", base, "--fresh", ".2")
        seed = 624557 if name == "adaptive" else recipe.seed + 99871
        check = draw(tag + "-check", seed, "--replay", base, "--confirm")
        contrast = ["--base", "boost", "--by", recipe.split]
        if name == "readers":
            contrast = ["--vary", "origin", "--base", "1", "--metrics", "allocated"]
        elif name == "pauses":
            # Individual timing calls distort rates. Use the paired untimed
            # boundaries for throughput and the service client for maxima.
            contrast = ["job=build", "--base", "boost", "--by", "reserve,window"]
        if name not in ("growth", "settlement", "capacity"):
            invoke("decision", base, *contrast, "--check", check)
        base = check
        if name in (
            "pauses",
            "growth",
            "settlement",
            "records",
            "capacity",
            "readers",
            "queued",
        ):
            extra = ["--trajectory", trajectory] if memory else []
            invoke("measurements", name, base, *extra)
    if not args.show:
        print(f"Results in {survey.folder(base) / 'summary.csv'}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "recipes",
        nargs="+",
        choices=RECIPES,
        metavar="WORKLOAD",
        help=", ".join(RECIPES),
    )
    parser.add_argument(
        "--tag",
        default=datetime.now().strftime("local-%Y%m%d-%H%M%S"),
        help="New run prefix under runs/ (default includes current time)",
    )
    src = parser.add_mutually_exclusive_group()
    src.add_argument(
        "--binary",
        type=Path,
        help="Use prebuilt drivers in this directory and skip make",
    )
    src.add_argument(
        "--fetch-boost",
        action="store_true",
        help="Fetch and verify Boost 1.90.0 headers under build/ (requires curl and tar)",
    )
    parser.add_argument(
        "--books",
        type=Path,
        default=BUILD,
        help="For text, folder with pg100 and pg2701 .txt or .body files",
    )
    parser.add_argument(
        "--columns",
        type=Path,
        default=BUILD / "columns",
        help="For records, directory with the ten verified .u64 columns",
    )
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument(
        "--show",
        action="store_true",
        help="Show the survey and report commands, without building or running",
    )
    modes.add_argument(
        "--inputs-only",
        action="store_true",
        help="Prepare the input files without running a benchmark",
    )
    args = parser.parse_args()
    if len(set(args.recipes)) != len(args.recipes):
        parser.error("specify each workload once")
    if args.binary:
        args.binary = args.binary.resolve(strict=True)
    args.columns = args.columns.resolve()
    if not args.inputs_only:
        for recipe in args.recipes:
            suffixes = [""]
            if recipe != "quick":
                suffixes += ["-check"]
            if recipe == "adaptive":
                suffixes += ["-again"]
            for suffix in suffixes:
                name = args.tag + "-" + recipe + suffix
                if survey.folder(name).exists() and not args.show:
                    raise ValueError(
                        f"{name} already exists. Use --tag to choose another prefix."
                    )
    for recipe in args.recipes:
        run(args, recipe)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, sp.SubprocessError) as e:
        sys.exit(f"evaluate: {e}")
