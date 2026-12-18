#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Draw the README and performance guide from the recorded operator and growth data."""

import argparse
import csv
import math
import sys
from pathlib import Path
from statistics import geometric_mean, median
from xml.sax.saxutils import escape

from survey import ROOT

# The label, recipe and treatment are adjacent to make each point auditable.
JOBS = (
    ("Build", "Reserved", "build", "100"),
    ("", "¼ reserved", "build", "25"),
    ("Group", "From empty", "group", ""),
    ("Count", "Uniform", "count", "0"),
    ("", "30% hot", "count", "30"),
    ("Read", "2.8M · 95% hit", "lookup", "2800417/95"),
    ("", "2.8M · 5% hit", "lookup", "2800417/5"),
    ("", "52k · 95% hit", "lookup", "52127/95"),
    ("", "52k · 5% hit", "lookup", "52127/5"),
    ("Join", "All rows", "join", "100"),
    ("", "7% selected", "join", "7"),
    ("BFS", "3 hops", "graph", "3"),
    ("", "Full traversal", "graph", "0"),
    ("Match", "Other book", "text", "heldout"),
    ("", "Excerpt", "text", "excerpt"),
)


class Plot:
    def __init__(self, width, height, title, description):
        self.width = width
        self.body = [
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img">',
            f"<title>{escape(title)}</title><desc>{escape(description)}</desc>",
            """<style>
text{font-family:"DejaVu Sans",Arial,sans-serif;font-size:15px;fill:#113343;font-variant-numeric:tabular-nums}
.title{font-size:23px;font-weight:bold}.label{font-weight:bold}.key{fill:#4a606b;font-size:14px}
.up{fill:#006b5b}.down{fill:#b23b1e}.end{font-weight:bold}
.track{stroke:#99aaaf;stroke-width:2}.grid{stroke:#dbe4e4}.base{stroke:#799299}
.ikeaht{fill:#006b5b}.boost{fill:#634998}
path.ikeaht,path.boost{stroke:#006b5b;stroke-width:2.2;fill:none;stroke-linejoin:round}
path.boost{stroke:#634998}
</style>
<rect width="100%" height="100%" fill="#fbfcfa"/>""",
        ]
        self.text(24, 36, title, "title")

    def text(self, x, y, label, style="", anchor="start"):
        self.body.append(
            f'<text x="{x:.1f}" y="{y:.1f}" text-anchor="{anchor}" class="{style}">{escape(str(label))}</text>'
        )

    def line(self, x, y, u, v, style="grid"):
        self.body.append(
            f'<path class="{style}" d="M{x:.1f} {y:.1f}L{u:.1f} {v:.1f}"/>'
        )

    def trace(self, points, arm):
        path = "L".join(f"{x:.1f} {y:.1f}" for x, y in points)
        self.body.append(f'<path class="{arm}" d="M{path}"/>')

    def dot(self, x, y, solid, style="up", radius=5):
        fill = (
            f'class="{style}"'
            if solid
            else 'fill="#fbfcfa" stroke="#284b5b" stroke-width="2"'
        )
        self.body.append(
            f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{radius if solid else 4}" {fill}/>'
        )

    def write(self, path):
        path.write_text("\n".join([*self.body, "</svg>", ""]), encoding="utf-8")


def compare(data, host, recipe, case, n):
    # Fix one native API and concurrency level for the whole panel.
    # An eight-worker budget permits serial flat_map when it is quicker.
    elapsed = data[host, recipe, case]
    ref = min(
        t for (p, name), t in elapsed.items() if p <= n and name.startswith("boost")
    )
    mode = "frozen" if (n, "frozen") in elapsed else "ikeaht"
    return ref / elapsed[n, mode]


# Use the same groups in both overviews. Read populations have different
# footprints, and the two can disagree about which map is faster.
def families():
    groups = {}
    for _, _, job, key in JOBS:
        if job == "lookup":
            name = job + "/" + key.split("/")[0]
        else:
            name = job
        groups.setdefault(name, []).append((job, key))
    return groups


FAMILIES = families()
LABELS = {
    "build": "Build index",
    "group": "Group events",
    "count": "Update counts",
    "lookup/2800417": "Read 2.8M",
    "lookup/52127": "Read 52k",
    "join": "Join",
    "graph": "BFS",
    "text": "Match passages",
}


def ranges(data, host, workers):
    for name, cases in FAMILIES.items():
        rates = [compare(data, host, job, key, workers) for job, key in cases]
        yield name, (min(rates), max(rates))


def summary(data, hosts, stacked=False):
    title = "IkeaHT throughput vs Boost"
    sub = "Range across settings   ·   Higher is faster   ·   1× is a tie"
    width = 446 if stacked else 964
    left = 144 if stacked else 174
    block = (width - left - 12) if stacked else (width - left - 44) / 2
    cell = block / len(hosts)
    row = 33 if stacked else 39
    panel = 80 + row * len(FAMILIES)
    chart = Plot(
        width, (78 if stacked else 65) + panel * (2 if stacked else 1), title, sub
    )
    chart.body.append("<style>.faster{fill:#004e41}.slower{fill:#922e16}</style>")
    chart.text(24, 62, sub, "key")
    for team, n in enumerate((1, 8)):
        x0 = left if stacked else left + team * (block + 20)
        y0 = 93 + team * panel if stacked else 93
        chart.text(
            x0 + block / 2, y0, "1 worker" if n == 1 else "8 workers", "label", "middle"
        )
        chart.line(x0, y0 + 10, x0 + block, y0 + 10, "base")
        for i, host in enumerate(hosts):
            x = x0 + i * cell
            chart.text(x + cell / 2, y0 + 33, host, "key", "middle")
            for j, (name, (low, high)) in enumerate(ranges(data, host, n)):
                y = y0 + 43 + j * row
                if i == 0 and (stacked or not team):
                    chart.text(
                        15 if stacked else 24,
                        y + row / 2 + 5,
                        LABELS[name],
                        "label" if not stacked else "",
                    )
                midpoint = x + cell / 2
                # Shade by the setting closest to a tie. Mixed results stay neutral.
                near = max(low, min(1, high))
                style = "faster" if near > 1 else ("slower" if near < 1 else "")
                fill = "#00745f" if near > 1 else ("#cb461d" if near < 1 else "#466578")
                opacity = 0.046 + 0.24 * min(1, abs(math.log2(near)) / 2)
                chart.body.append(
                    f'<rect x="{x + 1:.1f}" y="{y + 1:.1f}" width="{cell - 2:.1f}" height="{row - 2:.1f}" fill="{fill}" opacity="{opacity:.3f}"/>'
                )
                a, b = (f"{r:.2f}" for r in (low, high))
                chart.text(
                    midpoint,
                    y + row / 2 + 5,
                    a if a == b else f"{a}–{b}",
                    style,
                    "middle",
                )
    return chart


def detailed(data, hosts, stacked=False):
    title = (
        "IkeaHT throughput vs Boost"
        if stacked
        else "IkeaHT throughput relative to Boost"
    )
    sub = "Each endpoint uses the fastest measured Boost configuration within its worker budget."
    pairs = {
        (host, job, key): tuple(compare(data, host, job, key, n) for n in (1, 8))
        for host in hosts
        for _, _, job, key in JOBS
    }
    extent = [math.log2(x) for pair in pairs.values() for x in pair]
    lo, hi = min(-1, math.floor(min(extent))), max(3, math.ceil(max(extent)))
    columns = 1 if stacked else len(hosts)
    width = 484 if stacked else 1000
    panel = (width - 244) / columns
    gutter = panel / 2 - 64
    height = 114 + 604 * (len(hosts) if stacked else 1)
    chart = Plot(width, height, title, sub + " Values above 1× favor IkeaHT.")
    if stacked:
        chart.dot(30, 62, False)
        chart.text(44, 67, "1 worker", "key")
        chart.dot(150, 62, True)
        chart.text(164, 67, "8 workers", "key")
        chart.text(width - 24, 67, "Higher is faster", "key", "end")
    else:
        chart.text(24, 62, sub, "key")
        chart.dot(30, 99, False)
        chart.text(44, 104, "1 worker", "key")
        chart.dot(30, 123, True)
        chart.text(44, 128, "8 workers", "key")
    for i, host in enumerate(hosts):
        col = i % columns
        top = 139 + i // columns * 604
        x = 230 + panel * (col + 0.5)
        chart.text(
            x if not stacked else 24,
            top - (37 if not stacked else 11),
            host,
            "label",
            "middle" if not stacked else "start",
        )

        def position(exponent, center=x):
            return center + gutter * (2 * (exponent - lo) / (hi - lo) - 1)

        bottom = top + 527
        for power in range(lo, hi + 1):
            u = position(power)
            if hi - lo <= 4 or power % 2 == 0:
                chart.text(
                    u,
                    top - 11,
                    "½×" if power == -1 else f"{2**power:g}×",
                    "key",
                    "middle",
                )
            chart.line(u, top, u, bottom, "base" if power == 0 else "grid")
        left, right = x - gutter - 17, x + gutter + 17
        chart.dot(left - 16, top - 16, False)
        chart.dot(right + 18, top - 16, True)
        y = top
        for label, case, recipe, key in JOBS:
            if label:
                if not col:
                    chart.line(24, y, width - 18, y)
                    chart.text(24, y + 24, label, "label")
                y += 11
            y += 13
            if not col:
                chart.text(94, y, case)
            single, team = pairs[host, recipe, key]
            a, b = position(math.log2(single)), position(math.log2(team))
            style = "up" if team >= 1 else "down"
            chart.line(a, y - 10, b, y, "track")
            chart.dot(a, y - 10, False)
            chart.dot(b, y, True, style)
            chart.text(left, y, f"{single:.2f}", "key", "end")
            chart.text(right, y, f"{team:.2f}", style + " end")
            y += 17
    foot = "Log scale   ·   Five paired walks per row."
    chart.text(
        24,
        height - 21,
        foot
        if stacked
        else foot
        + "   Rates above 1× favor IkeaHT. Each step to the right doubles the ratio.",
        "key",
    )
    return chart


def construction(data, hosts):
    title = "Reserved construction"
    sub = "Millions of key–value pairs per second, including setup and settlement"
    values = []
    for host in hosts:
        ns = data[host, "build", "100"]
        values.append([1000 / ns[n, "ikeaht"] for n in (1, 2, 4, 8)])
    height = 164 + 52 * len(hosts)
    chart = Plot(894, height, title, sub)
    chart.text(24, 62, sub, "key")
    top = math.ceil(max(v for row in values for v in row) / 100) * 100

    def pos(rate):
        return 175 + rate * 406 / top

    for j in range(5):
        rate = j * top / 4
        chart.text(pos(rate), 102, f"{rate:g}", "key", "middle")
        chart.line(pos(rate), 113, pos(rate), height - 54)
    for x, label in [(686, "1 worker"), (774, "8 workers"), (864, "Gain")]:
        chart.text(x, 102, label, "key", "end")
    for j, (host, rates) in enumerate(zip(hosts, values, strict=True)):
        y = 138 + 52 * j
        chart.text(24, y + 5, host, "label")
        chart.line(pos(rates[0]), y, pos(rates[-1]), y, "track")
        for i, v in enumerate(rates):
            x = pos(v)
            if i in (0, 3):
                chart.dot(x, y, i == 3)
            else:
                chart.body.append(
                    f'<rect fill="#65808c" x="{x - 3.5:.1f}" y="{y - 3.5}" width="7" height="7"/>'
                )
        chart.text(686, y + 5, round(rates[0]), "", "end")
        chart.text(774, y + 5, round(rates[3]), "up end", "end")
        chart.text(864, y + 5, f"{rates[3] / rates[0]:.2f}×", "", "end")
    chart.text(
        24,
        height - 21,
        "IkeaHT   ·   Open circles show one worker, squares two and four, filled circles eight.",
        "key",
    )
    return chart


def space(data, host):
    """Collapse paired queries on the same kind of index only for display."""
    rows = []
    for name, cases in FAMILIES.items():
        row = {1: [], 8: []}
        for n, pairs in row.items():
            for job, key in cases:
                sizes = data[host, job, key]
                arm = "frozen" if (n, "frozen") in sizes else "ikeaht"
                pairs.append((sizes[n, arm], sizes[n, "boost"]))
        rows.append((LABELS[name], len(cases), row))
    return allocation(
        rows,
        "Space requested for the live indexes",
        host,
        "Table and worker storage in MiB",
        "Settings",
        "Rows combine settings that use the same kind of index. Each of the 15 settings counts once in the median.",
    )


def records(path, host):
    names = {
        "cluster1": "Cache key · 1",
        "cluster19": "Cache key · 19",
        "cluster39": "Cache key · 39",
        "cluster52": "Cache key · 52",
        "wiki": "8-byte pattern",
        "user": "Visitor",
        "address": "Client address",
        "pair": "User pair",
        "patent": "Cited patent",
        "taxi": "Route and hour",
    }
    with path.open() as f:
        rows = list(csv.DictReader(f))
    if not rows or "peak_rss" not in rows[0]:
        raise ValueError("the count figure needs the Linux records memory replay")
    size = {
        (r["dataset"], int(r["workers"]), r["strategy"]): int(r["peak_rss"])
        for r in rows
    }
    if len(size) != 4 * len(names) or len(size) != len(rows):
        raise ValueError("expected both maps and both teams for each count column")
    jobs = []
    for key, label in names.items():
        (count,) = {int(r["entries"]) for r in rows if r["dataset"] == key}
        row = {n: [(size[key, n, "ikeaht"], size[key, n, "boost"])] for n in (1, 8)}
        jobs.append((label, count, row))
    return allocation(
        sorted(jobs, key=lambda r: r[1]),
        "Peak RAM to group 2.5 million rows",
        host,
        "Peak RSS above the input baseline in MiB",
        "Groups",
        "Each input counts once. Both maps start empty. Peaks include the workers and writing one result per group.",
    )


def allocation(rows, title, host, metric, unit, foot):
    levels = (1, 8)
    height = 237 + 36 * len(rows)
    subtitle = f"{host}   ·   {metric}   ·   Smaller is farther left on the log scale"
    chart = Plot(974, height, title, subtitle)
    chart.text(24, 62, subtitle, "key")

    def marker(x, y, dot):
        if dot:
            chart.dot(x, y, True, "boost")
        else:
            chart.body.append(
                f'<rect class="ikeaht" x="{x - 5:.1f}" y="{y - 5}" width="10" height="10"/>'
            )

    for index, name in enumerate(("IkeaHT", "Boost")):
        x = 742 + index * 115
        marker(x, 32, index)
        chart.text(x + 15, 37, name, name.lower() + " label")

    # Absolute sizes accompany the two points. All rows and panels
    # use the same log scale, including the small indexes.
    grid = []
    for _, _, jobs in rows:
        grid.append(
            [
                tuple(geometric_mean(x) / MIB for x in zip(*jobs[n], strict=True))
                for n in levels
            ]
        )
    extents = [math.log2(x) for group in grid for pair in group for x in pair]
    lo = 2 * math.floor(min(extents) / 2)
    hi = max(lo + 2, math.ceil(max(extents)))
    stride = 2 if hi - lo <= 10 else 4
    for i, (label, count, _) in enumerate(rows):
        y = 140 + i * 36
        chart.line(24, y, 950, y)
        chart.text(24, y + 23, label)
        chart.text(237, y + 23, f"{count:,}", "key", "end")
    chart.text(24, 126, "Index" if unit == "Settings" else "Group by", "key")
    chart.text(237, 126, unit, "key", "end")
    y = 140 + len(rows) * 36
    chart.line(24, y, 950, y, "base")
    chart.text(24, y + 28, "Median saving", "label")
    chart.text(24, y + 54, "Smaller with IkeaHT", "key")
    for j, n in enumerate(levels):
        x = 269 + 357 * j

        def pos(p, start=x):
            return start + 164 * (p - lo) / (hi - lo)

        chart.text(x, 98, "1 worker" if n == 1 else "8 workers", "label")
        for p in range(lo, hi + 1, stride):
            chart.text(pos(p), 126, f"{2**p:g}", "key", "middle")
            chart.line(pos(p), 140, pos(p), y)
        chart.text(x + 249, 126, "IkeaHT", "ikeaht label", "end")
        chart.text(x + 322, 126, "Boost", "boost label", "end")
        for i, pair in enumerate(grid):
            a, b = pair[j]
            u, v = pos(math.log2(a)), pos(math.log2(b))
            middle = 158 + i * 36
            chart.line(u, middle - 4, v, middle + 4, "track")
            marker(u, middle - 4, False)
            marker(v, middle + 4, True)
            chart.text(x + 249, middle + 5, f"{a:.2f}", "", "end")
            chart.text(x + 322, middle + 5, f"{b:.2f}", "", "end")
        benefit = [1 - a / b for _, _, series in rows for a, b in series[n]]
        change = median(benefit)
        chart.text(
            x, y + 28, f"{change:.0%}", "up label" if change >= 0 else "down label"
        )
        chart.text(
            x,
            y + 54,
            f"{sum(v > 0 for v in benefit)} of {len(benefit)}"
            + (" settings" if unit == "Settings" else " columns"),
            "key",
        )
    chart.text(24, height - 16, foot, "key")
    return chart


MIB = 2**20
ARMS = {"ikeaht": "IkeaHT", "boost": "Boost"}
N = 2**21
BLOCK = 16384
INTERVALS = range(BLOCK, N + 1, BLOCK)
# The trajectory driver measures the first 16k rows wave by wave.
CHECKPOINTS = (*range(256, BLOCK + 1, 256), *range(BLOCK + 4096, N + 1, 4096))


def zero_hint(path):
    with path.open() as f:
        return [r for r in csv.DictReader(f) if r["reserve"] == "0"]


def samples(rows, fields, ends):
    pairs = {}
    for arm in ARMS:
        series = [
            {k: int(r[k]) for k in ("end", *fields)}
            for r in rows
            if r["strategy"] == arm
        ]
        pairs[arm] = sorted(series, key=lambda x: x["end"])
        if [r["end"] for r in pairs[arm]] != list(ends):
            raise ValueError(f"unmatched or incomplete growth curve for {arm}")
    return pairs


def at(chart, end):
    return 88 + (min(674, chart.width - 22) - 88) * end / N


def track(chart, label, top, bottom, ticks, height, legend):
    chart.text(24, top - 17, label, "label")
    chart.text(at(chart, N), top - 17, legend, "key", "end")
    for value, name in ticks:
        y = height(value)
        chart.line(at(chart, 0), y, at(chart, N), y)
        chart.text(75, y + 5, name, "key", "end")
    for v in range(0, 2000001, 500000):
        chart.line(at(chart, v), top, at(chart, v), bottom)


def baseline(chart, bottom):
    chart.line(at(chart, 0), bottom, at(chart, N), bottom, "base")
    for v in range(0, 2000001, 500000):
        chart.text(
            at(chart, v),
            bottom + 23,
            ("0" if v == 0 else f"{v / 1e6:g}M"),
            "key",
            "middle",
        )
    if chart.width > 710:
        chart.text(710, bottom + 23, "Keys inserted", "key")
    else:
        chart.text(24, bottom + 23, "Keys", "key")


def curve(chart, rows, position, arm, blocks=False):
    points = []
    for row in rows:
        x = at(chart, row["end"])
        y = position(row)
        if blocks:
            points.append((at(chart, row["end"] - BLOCK), y))
        points.append((x, y))
    chart.trace(points, arm)


def beside(chart, y, title, fields, pairs):
    chart.text(710, y, title, "label")
    for x, label in zip((858, 946), fields, strict=True):
        chart.text(x, y + 30, label, "key", "end")
    for i, (arm, name) in enumerate(ARMS.items()):
        baseline = y + 57 + i * 33
        chart.line(710, baseline - 19, 946, baseline - 19)
        chart.text(710, baseline, name, arm + " label")
        for x, value in zip((858, 946), pairs[arm], strict=True):
            chart.text(x, baseline, value, arm, "end")


def labelled(chart):
    for x, (arm, name) in zip((718, 850), ARMS.items(), strict=True):
        chart.line(x, 36, x + 31, 36, arm)
        chart.text(x + 41, 41, name, arm + " label")


def duration(ns):
    ns = int(ns)
    return f"{ns / 1e6:.2f} ms" if ns >= 1e6 else f"{ns / 1000:.1f} µs"


def scale(chart, top, bottom, label, legend, high):
    step = max(1, math.ceil(high / 10) * 2)

    def y(v):
        return bottom - (bottom - top) * v / (5 * step)

    ticks = [(i * step, i * step) for i in range(6)]
    track(chart, label, top, bottom, ticks, y, legend)
    return y


def high_water_marks(rows):
    """Locate a transient only in the interval that first reports it."""
    high = 0
    for row in rows:
        peak = row["peak_rss"]
        if peak < max(high, row["rss"]):
            raise ValueError("inconsistent RSS high-water mark")
        if peak > high and (peak > row["rss"] or peak == rows[-1]["peak_rss"]):
            yield row
        high = peak


def growth(report, traces, host, stacked=False):
    title = "Growing from empty" if stacked else "Growing an index without a size hint"
    desc = "Resident memory above the prepared input and time until control returns to the application."
    chart = Plot(440, 824, title, desc) if stacked else Plot(970, 632, title, desc)
    if stacked:
        chart.text(24, 62, f"{host}   ·   One worker   ·   64 rows per turn", "key")
        chart.text(24, 103, "RSS above input  ·  MiB", "label")
        chart.text(266, 103, "IkeaHT", "ikeaht label")
        chart.text(350, 103, "Boost", "boost label")
    else:
        chart.text(
            24,
            62,
            f"{host}   ·   One worker   ·   {N:,} keys   ·   64 rows per turn",
            "key",
        )
        labelled(chart)
    peak = {k: rows[-1]["peak_rss"] / MIB for k, rows in traces.items()}
    final = {k: rows[-1]["rss"] / MIB for k, rows in traces.items()}
    y = scale(
        chart,
        120,
        310,
        "" if stacked else "Resident memory",
        "" if stacked else "Process RSS above the input baseline   ·   MiB",
        max(peak.values()),
    )
    for arm, rows in traces.items():
        curve(chart, rows, lambda r: y(r["rss"] / MIB), arm)
        for row in high_water_marks(rows):
            x = at(chart, row["end"])
            top = y(row["peak_rss"] / MIB)
            base = y(row["rss"] / MIB)
            chart.line(x, base, x, top, arm)
            if row["peak_rss"] == rows[-1]["peak_rss"]:
                chart.dot(x, top, True, arm)
                if peak[arm] == max(peak.values()):
                    left = x > at(chart, N / 2)
                    chart.text(
                        x + (-12 if left else 12),
                        top + 14,
                        f"{peak[arm]:.2f} MiB peak",
                        arm + " label",
                        "end" if left else "start",
                    )
            elif base - top > 1:  # Skip caps within the thickness of the trace.
                chart.dot(x, top, True, arm, radius=3)

    fields = [
        ("Peak MiB", {k: f"{peak[k]:.2f}" for k in ARMS}),
        ("Final MiB", {k: f"{final[k]:.2f}" for k in ARMS}),
        ("Extra MiB", {k: f"{peak[k] - final[k]:.2f}" for k in ARMS}),
        ("Peak / final", {k: f"{peak[k] / final[k]:.2f}×" for k in ARMS}),
    ]

    def totals(x, top, rows):
        for cell, (arm, name) in zip((x - 86, x), ARMS.items(), strict=True):
            chart.text(cell, top, name, arm + " label", "end")
        left = 24 if stacked else 704
        for i, (label, values) in enumerate(rows):
            row = top + (i + 1) * (28 if stacked else 35)
            chart.line(left, row - 20, x, row - 20)
            chart.text(left, row, label)
            for cell, (arm, value) in zip((x - 86, x), values.items(), strict=True):
                chart.text(cell, row, value, arm + (" label" if i == 0 else ""), "end")

    # Each input interval owns a full step. Do not interpolate a single
    # slow call over the surrounding parts of the stream.
    intervals = samples(
        zero_hint(report / "intervals.csv"), ("median_max_ns",), INTERVALS
    )
    levels = [
        math.log10(r["median_max_ns"] / 1000)
        for rows in intervals.values()
        for r in rows
    ]
    low, high = math.floor(2 * min(levels)) / 2, math.ceil(max(levels))

    def pause(ns):
        return 560 - (math.log10(ns / 1000) - low) * 184 / (high - low)

    labels = [
        (10 ** (p + 3), f"{10**p:g} µs" if p < 3 else f"{10 ** (p - 3)} ms")
        for p in range(math.ceil(low), high)
    ]
    track(
        chart,
        "Longest pause per 16,384 inputs",
        376,
        560,
        labels,
        pause,
        "Log scale" if stacked else "Median of 15 builds   ·   Log scale",
    )
    for arm, rows in intervals.items():
        curve(chart, rows, lambda r: pause(r["median_max_ns"]), arm, True)
    times = {
        r["strategy"]: (duration(r["median_max_ns"]), duration(r["submit_max_ns"]))
        for r in zero_hint(report / "pauses.csv")
        if r["window"] == "64"
    }
    baseline(chart, 560)
    if stacked:
        chart.text(24, 334, "Stems show peaks between samples.", "key")
        for i, stat in enumerate(("Median longest pause", "Worst pause")):
            fields.append((stat, {k: times[k][i] for k in ARMS}))
        totals(416, 626, fields)
    else:
        totals(946, 141, fields)
        beside(chart, 418, "Longest pause per build", ("Median", "Worst"), times)
        chart.text(
            24,
            614,
            "Stems show peaks between samples. Large dots mark each map’s highest resident memory.",
            "key",
        )
    return chart


def residency(traces, host):
    title = "Load and resident cost per entry"
    sub = f"{host}   ·   One worker   ·   No reservation   ·   64-bit keys and values"
    chart = Plot(970, 546, title, sub)
    chart.text(24, 62, sub, "key")
    labelled(chart)

    def load(fraction):
        return 278 - 158 * fraction

    track(
        chart,
        "Live entries ÷ destination slots",
        120,
        278,
        [(p / 100, f"{p}%") for p in (0, 25, 50, 75, 100)],
        load,
        "A drop marks a change of capacity",
    )
    capacity = {}
    for arm, rows in traces.items():
        curve(chart, rows, lambda r: load(r["live"] / r["capacity"]), arm)
        capacity[arm] = (
            f"{rows[-1]['capacity']:,}",
            f"{rows[-1]['live'] / rows[-1]['capacity']:.1%}",
        )
    beside(chart, 150, "At the end of the stream", ("Slots", "Load"), capacity)

    def per_key(r):
        return r["rss"] / r["live"]

    series = {k: [r for r in rows if r["live"] >= 32768] for k, rows in traces.items()}
    y_key = scale(
        chart,
        332,
        476,
        "Resident bytes per live entry",
        "Snapshots from 32,768 keys",
        max(per_key(r) for rows in series.values() for r in rows),
    )
    for arm, rows in series.items():
        curve(chart, rows, lambda r: y_key(per_key(r)), arm)
    cost = {
        k: (f"{max(map(per_key, rows)):.2f}", f"{per_key(rows[-1]):.2f}")
        for k, rows in series.items()
    }
    beside(chart, 353, "Bytes per live entry", ("Highest", "Final"), cost)
    baseline(chart, 476)
    chart.text(
        24,
        528,
        "These samples show memory between calls. A peak inside a call is visible in the process high-water mark.",
        "key",
    )
    return chart


def read(path, column="ns"):
    data = {}
    for row in csv.DictReader(path):
        arms = data.setdefault((row["host"], row["recipe"], row["case"]), {})
        key = int(row["workers"]), row["strategy"]
        if key in arms:
            raise ValueError(f"duplicate result for {row}")
        value = float(row[column])
        if not math.isfinite(value) or value <= 0:
            raise ValueError(f"expected a positive {column} for {row}")
        arms[key] = value
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, help="Local results.py CSV")
    parser.add_argument(
        "--records", type=Path, help="Local records.csv from the records recipe"
    )
    parser.add_argument(
        "--growth", type=Path, help="Report folder produced by the pauses recipe"
    )
    parser.add_argument("--host", default="local", help="Label for local measurements")
    parser.add_argument("--out", type=Path, default=ROOT / "build/figures")
    args = parser.parse_args()
    shipped = not (args.data or args.growth or args.records)
    if shipped:
        args.data = ROOT / "bench/results.csv"
        args.growth = ROOT / "bench/measurements"
        args.host = "Ryzen 9700X"
        args.records = args.growth / "records.csv"
    args.out.mkdir(exist_ok=True, parents=True)
    if args.records:
        records(args.records, args.host).write(args.out / "columns.svg")
    if args.growth:
        rows = zero_hint(args.growth / "trajectory.csv")
        traces = samples(
            [r for r in rows if r["stage"] == "insert"],
            ("rss", "peak_rss", "capacity", "live", "bytes"),
            CHECKPOINTS,
        )
        bounds = samples(
            [r for r in rows if r["stage"] in ("setup", "settled")],
            ("rss", "peak_rss"),
            (0, N),
        )
        history = {a: [bounds[a][0], *traces[a], bounds[a][1]] for a in ARMS}
        growth(args.growth, history, args.host).write(args.out / "growth.svg")
        growth(args.growth, history, args.host, stacked=True).write(
            args.out / "growth-stacked.svg"
        )
        residency(traces, args.host).write(args.out / "residency.svg")
    if not args.data:
        return
    with args.data.open(encoding="utf-8") as f:
        data = read(f)
    # First three complete suites and first seven construction series,
    # retaining the row order in the file.
    hosts = list(dict.fromkeys(host for host, _, _ in data))
    full = [h for h in hosts if all((h, job, key) in data for _, _, job, key in JOBS)]
    builds = [h for h in hosts if (h, "build", "100") in data]
    if not (full or builds):
        raise ValueError("the figures need 'build' or a full set of operator recipes")
    if full:
        summary(data, full[:3]).write(args.out / "overview.svg")
        summary(data, full[:3], stacked=True).write(args.out / "overview-stacked.svg")
        detailed(data, full[:3]).write(args.out / "throughput.svg")
        detailed(data, full[:3], stacked=True).write(
            args.out / "throughput-stacked.svg"
        )
        with args.data.open(encoding="utf-8") as f:
            space(read(f, "bytes"), full[0]).write(args.out / "memory.svg")
    if builds:
        construction(data, builds[:7]).write(args.out / "construction.svg")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError) as e:
        sys.exit(f"figures: {e}")
