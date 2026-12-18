#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Measure linked code in a Linux client and the cost of adding types or callbacks."""

import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROFILE = {
    "local": (),
    "team": ("TEAM",),
    "types": ("TEAM", "TYPES"),
    "callbacks": ("TEAM", "CALLBACKS"),
}


def read(*cmd):
    return subprocess.check_output(cmd, text=True)


def linked(exe):
    """Count the union of symbol address ranges. Alias bytes count once."""
    matches = []
    for line in read("nm", "-CS", "--defined-only", exe).splitlines():
        p = line.split(maxsplit=3)
        if (
            len(p) == 4
            and p[2] in {"t", "T", "W", "w"}
            and re.search(r"(?<![:\w])ikea::ht::", p[3])
        ):
            matches.append((int(p[0], 16), int(p[1], 16), p[3]))
    count = end = 0
    for start, length, _ in sorted(matches):
        count += max(0, start + length - max(end, start))
        end = max(end, start + length)
    total = sum(
        int(s.split()[1])
        for s in read("size", "-A", exe).splitlines()
        if s.startswith(".text ")
    )
    if not 0 < count <= total:
        raise ValueError(f"{exe} has inconsistent symbol and section sizes")
    return {
        "text": total,
        "attributed": count,
        "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "largest": [
            [length, name]
            for _, length, name in sorted(matches, key=lambda m: -m[1])[:10]
        ],
    }


def review(args, temp):
    source = ROOT / "bench/client.cpp"
    if not (args.include / "ikea/ht.hpp").is_file():
        raise ValueError(f"{args.include} must contain ikea/ht.hpp")
    headers = sorted(args.include.rglob("*.hpp"))
    subprocess.run([args.formatter, "--dry-run", "--Werror", *headers], check=True)
    loc = json.loads(read("tokei", "--output", "json", args.include))["Total"]
    flags = ["-O3", "-DNDEBUG", "-std=c++20", "-pthread", *shlex.split(args.flags)]
    if args.phases:
        flags.append("-DIKEA_HT_AUDIT_PHASES=1")
    programs = {}
    print(f"{loc['code']} formatted header SLOC, {len(headers)} headers")
    for profile, options in PROFILE.items():
        exe = temp / profile
        subprocess.run(
            [
                args.cxx,
                *flags,
                *[f"-DIKEA_HT_AUDIT_{k}=1" for k in options],
                "-I",
                args.include,
                source,
                "-o",
                exe,
            ],
            check=True,
        )
        subprocess.run([exe], check=True, timeout=30)
        info = programs[profile] = linked(exe)
        print(
            f"{profile:12} {info['text']:7} .text  {info['attributed']:7} attributed bytes"
        )
    warnings = ["headers"] if loc["code"] > 7227 else []
    warnings += [k for k in ("local", "team") if programs[k]["attributed"] > 200 * 1024]
    increments = {}
    for key in ("types", "callbacks"):
        delta = (programs[key]["text"] - programs["team"]["text"]) / 5
        increments[key] = delta
        print(f"{key:12} {delta:7.1f} extra .text bytes per additional client")
        if delta > 15 * 1024:
            warnings.append(key)
    if warnings:
        print("Review levels exceeded for " + ", ".join(warnings))
    digests = {
        str(h.relative_to(args.include)): hashlib.sha256(h.read_bytes()).hexdigest()
        for h in headers
    }
    return {
        "compiler": read(args.cxx, "--version").splitlines()[0],
        "flags": flags,
        "sloc": loc["code"],
        "headers": digests,
        "client": hashlib.sha256(source.read_bytes()).hexdigest(),
        "programs": programs,
        "bytes_per_client": increments,
        "review": warnings,
    }


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Requires C++20, GNU nm and size, tokei and clang-format. "
        "Attributed bytes count the union of symbol ranges that name ikea::ht.",
    )
    parser.add_argument("--cxx", default=os.getenv("CXX", "c++"))
    parser.add_argument(
        "--flags", default="-march=native", help="additional compiler and linker flags"
    )
    parser.add_argument(
        "--include",
        type=Path,
        default=ROOT / "include",
        help="dedicated IkeaHT include directory (all headers are checked)",
    )
    parser.add_argument("--formatter", default="clang-format-21")
    parser.add_argument(
        "--phases",
        action="store_true",
        help="extend each team client with partition scans, early stop and a return to writing",
    )
    parser.add_argument(
        "--output",
        type=Path,
        help="write detailed JSON with header, client and executable identities",
    )
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory() as tmp:
            report = review(args, Path(tmp))
            if args.output:
                args.output.write_text(json.dumps(report, indent=2) + "\n")
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"footprint: {error}\n")


if __name__ == "__main__":
    main()
