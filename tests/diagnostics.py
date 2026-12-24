#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Compile small clients. A bad example must fail for the intended reason."""

import argparse
import os
import subprocess
import tempfile
from pathlib import Path

CLIENT = """#include <ikea/ht.hpp>
namespace ht = ikea::ht;
struct Padded { unsigned int n; unsigned char tag; };
int main() {
  ht::table<unsigned, unsigned> t;
  auto h = t.prepare([](ht::completion) noexcept {});
  auto set = h.bind(ht::op::set);
  auto add = h.bind(ht::op::modify, [](auto, bool, auto& v) noexcept { ++v; });
  auto get = h.bind(ht::op::get, [](ht::result<unsigned, unsigned>) {});
  auto scan = h.bind(ht::op::scan, [](auto) { return ht::scan_action::stop; });
  set(7, 42);
  add(7);
  get(7);
  h.close();
  while (t.pending()) t.progress();
}
"""
# Compiler diagnostics about arity and unsatisfied constraints vary by toolchain.
CASES = {
    "missing operand": ("set(7, 42)", "set(7)", None),
    "unexpected operand": ("get(7)", "get(7, 42)", None),
    "ambiguous scan stop": (
        "return ht::scan_action::stop",
        "return true",
        "a scan visitor returns void or scan_action",
    ),
    "copy of value": ("auto& v", "unsigned v", "writable value reference"),
    "ambiguous map update": (
        "++v;",
        "return ++v != 0;",
        "a map modifier returns void or modify_action",
    ),
    "throwing edit": ("auto& v) noexcept", "auto& v)", "const-invocable and noexcept"),
    "wrong visitor": (
        "ht::result<unsigned, unsigned>",
        "unsigned",
        "a result visitor must accept",
    ),
    "throwing finish": (
        "ht::completion) noexcept",
        "ht::completion)",
        "completion must accept",
    ),
    "combine on set": (
        "  get(7);",
        (
            "  ht::table<unsigned> members; auto edits = members.prepare(); "
            "edits.bind(ht::op::combine, [](auto, bool, auto&, auto) noexcept {});"
        ),
        None,
    ),
    "wrong column type": (
        "  get(7);",
        "  const unsigned short ids[] = {7}; get(ids);",
        None,
    ),
    "padded value": (
        "ht::table<unsigned, unsigned> t;",
        "ht::table<unsigned, Padded> other; ht::table<unsigned, unsigned> t;",
        None,
    ),
    "padded key": (
        "ht::table<unsigned, unsigned> t;",
        "ht::table<Padded> other; ht::table<unsigned, unsigned> t;",
        None,
    ),
}


def run(compiler, include, standard):
    windows = Path(compiler).stem.lower() in {"cl", "clang-cl"}
    flags = (
        [
            "/nologo",
            "/EHsc",
            f"/std:c++{standard}",
            "/permissive-",
            "/Zs",
            "/I" + str(include),
        ]
        if windows
        else [f"-std=c++{standard}", "-fsyntax-only", "-I", str(include)]
    )
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "client.cpp"

        def check(name, text, error=False, reason=None):
            path.write_text(text)
            p = subprocess.run(
                [compiler, *flags, str(path)],
                stdout=subprocess.PIPE,
                check=False,
                stderr=subprocess.STDOUT,
                text=True,
                errors="replace",
                timeout=60,
            )
            if (
                (p.returncode != 0) != error
                or p.returncode < 0
                or (reason and reason not in p.stdout)
            ):
                raise SystemExit(
                    f"{compiler} failed the {name} check (exit {p.returncode})\n{p.stdout}"
                )
            print(f"{compiler} checked {name}")

        check("valid client", CLIENT)
        for label, (before, after, reason) in CASES.items():
            assert CLIENT.count(before) == 1
            check(label, CLIENT.replace(before, after), True, reason)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.getenv("CXX", "c++"))
    parser.add_argument("--std", choices=["17", "20", "23"], default="20")
    args = parser.parse_args()
    run(args.cxx, Path(__file__).resolve().parents[1] / "include", args.std)
