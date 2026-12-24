#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Break the library in small random ways and see whether the tests notice.

    tests/mutate.py            try 40 faults
    tests/mutate.py 100 --seed 7 --only overflow.hpp

Each fault changes one operator, constant or statement in the headers. A
survivor is either a gap in the tests or a change that cannot matter, such
as a different threshold. Read the survivors after changing the headers or
the tests. There is no list to maintain and no score to reach.
"""

import argparse
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SWAPS = {
    " < ": " <= ",
    " <= ": " < ",
    " > ": " >= ",
    " >= ": " > ",
    " == ": " != ",
    " != ": " == ",
    " && ": " || ",
    " || ": " && ",
    " + ": " - ",
    " - ": " + ",
    " += ": " -= ",
    " |= ": " = ",
    " & ": " | ",
    " << ": " >> ",
    "true": "false",
    "false": "true",
    "(!": "(",
    "++": "--",
}
TOKENS = re.compile(
    "|".join(map(re.escape, sorted(SWAPS, key=len, reverse=True))) + r"|\b\d+\b"
)
# Hints, diagnostics and declarations change speed or fail to compile.
IGNORE = re.compile(
    r"prefetch|assert|contract_violation|^\s*(#|//|using|template|namespace|friend|_mm|default)"
)
STATEMENT = re.compile(r"^\s*(\+\+|--)?[a-z_][\w.\[\]>-]*(\(.*\)| [-+|&]?= .*)?;$")


def faults(only):
    for path in sorted((ROOT / "include").rglob("*.hpp")):
        if only not in path.name:
            continue
        for number, line in enumerate(path.read_text().split("\n")):
            code = line.split("//")[0].rstrip()
            if IGNORE.search(code):
                continue
            for m in TOKENS.finditer(code):
                new = SWAPS.get(m[0]) or str(int(m[0]) + 1)
                yield path, number, code[: m.start()] + new + code[m.end() :]
            if STATEMENT.match(code):
                yield path, number, "  ;"


def attempt(fault, args, sound):
    """Return the first test to notice, None for a survivor or False if invalid."""
    path, number, new = fault
    verdict = False
    with tempfile.TemporaryDirectory() as tmp:
        include = Path(tmp) / "include"
        shutil.copytree(ROOT / "include", include)
        target = include / path.relative_to(ROOT / "include")
        lines = target.read_text().split("\n")
        lines[number] = new
        target.write_text("\n".join(lines))
        for test in args.tests:
            program = Path(tmp) / test.stem
            command = [
                args.cxx,
                f"-std=c++{args.std}",
                "-pthread",
                "-O1",
                "-march=native",
                f"-I{include}",
                f"-fmacro-prefix-map={tmp}=",  # assert names the file
            ]
            if subprocess.run(
                [*command, test, "-o", program], capture_output=True, check=False
            ).returncode:
                return False
            # An identical program means that this target skips the line
            # or that the fault makes no difference.
            code = program.read_bytes()
            known = sound.setdefault(test, code)
            if known is not code and known == code:
                continue
            verdict = None
            try:
                if subprocess.run(
                    [program], capture_output=True, check=False, timeout=60
                ).returncode:
                    return test.stem
            except subprocess.TimeoutExpired:
                return f"{test.stem} (stuck)"
    return verdict


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("count", nargs="?", type=int, default=40)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--std", choices=["17", "20", "23"], default="20")
    parser.add_argument("--only", default="", help="part of a header's name")
    parser.add_argument("--cxx", default=os.getenv("CXX", "clang++"))
    suites = [
        ROOT / f"tests/{name}.cpp" for name in ("kernels", "handles", "costs", "model")
    ]
    parser.add_argument("--tests", nargs="*", type=Path, default=suites, metavar="FILE")
    args = parser.parse_args()
    # A suite that fails anyway would seem to notice everything.
    path = ROOT / "include/ikea/ht.hpp"
    sound = {}
    if (
        broken := attempt((path, 0, path.read_text().split("\n")[0]), args, sound)
    ) is not None:
        raise SystemExit(
            f"fix the {broken or 'build'} suite first, it fails without a fault"
        )
    pool = list(faults(args.only))
    random.Random(args.seed).shuffle(pool)
    tried = survived = 0
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() // 2) as workers:
        queue = iter(pool)
        running = {}
        while tried < args.count:
            while len(running) < min(workers._max_workers, args.count - tried):
                fault = next(queue, None)
                if not fault:
                    break
                running[workers.submit(attempt, fault, args, sound)] = fault
            if not running:
                break
            done, _ = concurrent.futures.wait(
                running, return_when=concurrent.futures.FIRST_COMPLETED
            )
            for job in done:
                path, number, new = running.pop(job)
                verdict = job.result()
                if verdict is False:
                    continue
                tried += 1
                survived += verdict is None
                print(
                    f"{verdict or 'SURVIVED':12} {path.name}:{number + 1}  {new.strip()}",
                    flush=True,
                )
    print(f"{survived} of {tried} faults survived")


if __name__ == "__main__":
    main()
