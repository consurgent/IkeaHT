#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
"""Redraw the figures and rewrite the tables from bench/results.

A table in docs/Performance.md sits between <!-- table: name --> and
<!-- end -->. Edit the function called name here, never the table.
"""

import csv
import math
import re
from statistics import geometric_mean
from xml.sax.saxutils import escape

import publish

ROOT = publish.bench.ROOT
RESULTS = ROOT / "bench/results"
TITLES = {"ryzen-9700x": "Ryzen 9700X", "graviton4": "Graviton4", "m1-pro": "M1 Pro"}
COLUMNS = {  # The recorded keys and how many are distinct.
    "cluster1": ("Cache key, cluster 1", 12157),
    "user": ("Web visitor", 56578),
    "address": ("Client address", 103745),
    "cluster52": ("Cache key, cluster 52", 534998),
    "taxi": ("Taxi route and hour", 935538),
    "wiki": ("Eight bytes of text", 1118567),
    "patent": ("Cited patent", 1149174),
    "cluster19": ("Cache key, cluster 19", 1513749),
    "pair": ("Pair of users", 2252112),
    "cluster39": ("Cache key, cluster 39", 2317680),
}
SIZES = publish.SIZES.split(",")
PLOTTED = SIZES[1:]  # The guide tabulates a thousand entries too.
MIB = 1 << 20


class Results:
    def __init__(self, stem):
        self.title, self.rows = TITLES[stem], {}
        with (RESULTS / f"{stem}.csv").open() as f:
            for r in csv.DictReader(f):
                self.rows[tuple(r[a] for a in publish.AXES), r["map"]] = r

    def get(self, map, field="ns", **axes):
        cell = publish.BASE | axes
        return float(self.rows[tuple(cell[a] for a in publish.AXES), map][field])

    def has(self, **axes):
        cell = publish.BASE | axes
        return (tuple(cell[a] for a in publish.AXES), "boost") in self.rows

    def ratio(self, *cells, field="ns", **axes):
        """Boost over IkeaHT, so above one favors IkeaHT."""
        pairs = [axes | cell for cell in cells or [{}]]
        return geometric_mean(
            self.get("boost", field, **c) / self.get("ikeaht", field, **c)
            for c in pairs
        )


MACHINES = {s: Results(s) for s in TITLES if (RESULTS / f"{s}.csv").exists()}
RYZEN = MACHINES["ryzen-9700x"]

# One panel for each kind of job, each averaged over the listed settings.
JOBS = {
    "Look up": [{"op": "get", "frozen": "1", "hit": h} for h in ("5", "50", "95")],
    "Update": [{"op": "add"}],
    "Group": [{"op": "group", "hit": h} for h in ("50", "95")],
    "Build": [{"op": "build", "reserve": r} for r in ("0", "100")],
}


def count(n):
    n = int(n)
    return f"{n // 10**6}M" if n >= 10**6 else f"{n // 1000}K" if n >= 1000 else str(n)


# ---- Figures ----


class Plot:
    STYLE = """<style>
text{font-family:"DejaVu Sans",Arial,sans-serif;font-size:15px;fill:#113343;font-variant-numeric:tabular-nums}
.title{font-size:22px;font-weight:bold}.label{font-weight:bold}.key{fill:#4a606b;font-size:13px}
.grid{stroke:#dbe4e4}.base{stroke:#5f7883}
path.a,path.b,path.c{fill:none;stroke-width:2.2;stroke-linejoin:round}
.a{stroke:#007a60}.b{stroke:#4f86c6}.c{stroke:#634998}
circle.a{fill:#007a60}circle.b{fill:#fbfcfa;stroke-width:2}circle.c{fill:#634998}
</style>"""

    def __init__(self, width, height, title, sub):
        self.width = width
        size = f'width="{width}" height="{height}" viewBox="0 0 {width} {height}"'
        self.body = [
            f'<svg xmlns="http://www.w3.org/2000/svg" {size} role="img">',
            f"<title>{escape(title)}</title><desc>{escape(sub)}</desc>{self.STYLE}",
            '<rect width="100%" height="100%" fill="#fbfcfa"/>',
        ]
        self.text(20, 34, title, "title")
        self.text(20, 58, sub, "key")

    def text(self, x, y, label, style="", anchor="start"):
        place = f'x="{x:.1f}" y="{y:.1f}" text-anchor="{anchor}" class="{style}"'
        self.body.append(f"<text {place}>{escape(str(label))}</text>")

    def line(self, points, style="grid"):
        path = "L".join(f"{x:.1f} {y:.1f}" for x, y in points)
        self.body.append(f'<path class="{style}" d="M{path}"/>')

    def dots(self, points, style):
        for x, y in points:
            self.body.append(
                f'<circle class="{style}" cx="{x:.1f}" cy="{y:.1f}" r="3.6"/>'
            )

    def key(self, x, y, label, style, dots=True):
        self.line([(x, y - 5), (x + 26, y - 5)], style)
        if dots:
            self.dots([(x + 13, y - 5)], style)
        self.text(x + 33, y, label)

    def write(self, name):
        path = ROOT / f"docs/figures/{name}.svg"
        path.write_text("\n".join([*self.body, "</svg>", ""]))


def scale(low, high, start, end, log=True):
    f = math.log if log else float
    return lambda v: start + (end - start) * (f(v) - f(low)) / (f(high) - f(low))


def overview(stacked):
    """Relative throughput against table size, for each job and machine."""
    machines = list(MACHINES.values())
    across = 2 if stacked else len(JOBS)
    wide, tall, left, top = (196, 128, 52, 150) if stacked else (212, 160, 54, 130)
    down = math.ceil(len(JOBS) / across) * (tall + 50)
    width = left + across * wide + 8
    p = Plot(
        width,
        top + len(machines) * (down + 34) - (38 if stacked else 24),
        "Throughput against Boost"
        if stacked
        else "IkeaHT’s throughput against Boost’s",
        "Each step up is twice as fast"
        if stacked
        else "by the number of entries in the table. Each step up is twice as fast.",
    )
    p.key(20 if stacked else width - 290, 88 if stacked else 34, "8 workers", "a")
    p.key(160 if stacked else width - 150, 88 if stacked else 34, "1 worker", "b")
    for row, machine in enumerate(machines):
        base = top + row * (down + 34)
        p.text(20, base - 24, machine.title, "label")
        for i, (job, cells) in enumerate(JOBS.items()):
            x0 = left + i % across * wide
            y0 = base + i // across * (tall + 50) + 12
            x = scale(int(PLOTTED[0]), int(PLOTTED[-1]), x0 + 6, x0 + wide - 24)
            y = scale(0.25, 9, y0 + tall, y0)
            p.text(x0 + 6, y0 - 9, job)
            for tick in (0.25, 0.5, 1, 2, 4, 8):
                p.line(
                    [(x0, y(tick)), (x0 + wide - 18, y(tick))],
                    "base" if tick == 1 else "grid",
                )
                if i % across == 0:
                    label = {0.25: "¼×", 0.5: "½×"}.get(tick, f"{tick:g}×")
                    p.text(x0 - 6, y(tick) + 5, label, "key", "end")
            for size in ("5000", "125000", "3000000"):
                p.text(x(int(size)), y0 + tall + 19, count(size), "key", "middle")
            for workers, style in (("1", "b"), ("8", "a")):
                ratios = [
                    machine.ratio(*cells, entries=n, workers=workers) for n in PLOTTED
                ]
                points = [
                    (x(int(n)), y(r)) for n, r in zip(PLOTTED, ratios, strict=True)
                ]
                p.line(points, style)
                p.dots(points, style)
    p.write("overview-stacked" if stacked else "overview")


def growth(stacked):
    """Resident memory and the longest turn in each block of 16,384 rows."""
    with (RESULTS / "ryzen-9700x-growth.csv").open() as f:
        rows = list(csv.DictReader(f))
    width, tall, left = (440, 230, 58) if stacked else (900, 230, 64)
    right = width - 20
    p = Plot(
        width,
        700,
        "Growing from empty",
        "Ryzen 9700X, one worker"
        if stacked
        else "Two million keys and values without a size hint. Ryzen 9700X, one worker.",
    )
    p.key(20 if stacked else width - 230, 88 if stacked else 34, "IkeaHT", "a", False)
    p.key(140 if stacked else width - 110, 88 if stacked else 34, "Boost", "c", False)
    x = scale(0, 1 << 21, left, right, log=False)
    top = max(float(r["peak"]) for r in rows) / MIB
    high = math.ceil(top / 20) * 20
    memory = scale(0, high, 128 + tall, 128, log=False)
    pause = scale(1e3, 1e8, 426 + tall, 426)
    p.text(20, 114, "Resident memory above the input, MiB, by entries", "label")
    p.text(20, 412, "Longest time without control, by entries", "label")
    for tick in range(0, high + 1, 20):
        p.line([(left, memory(tick)), (right, memory(tick))])
        p.text(left - 8, memory(tick) + 5, tick, "key", "end")
    for ns, label in (
        (1e3, "1 µs"),
        (1e4, "10 µs"),
        (1e5, "0.1 ms"),
        (1e6, "1 ms"),
        (1e7, "10 ms"),
        (1e8, "0.1 s"),
    ):
        p.line([(left, pause(ns)), (right, pause(ns))])
        p.text(left - 8, pause(ns) + 5, label, "key", "end")
    for base in (128, 426):
        for million in (0, 0.5, 1, 1.5, 2):
            p.text(
                x(million * 1e6),
                base + tall + 20,
                f"{million:g}M" if million else "0",
                "key",
                "middle",
            )
    for map, style in (("boost", "c"), ("ikeaht", "a")):
        mine = [
            {k: float(v) for k, v in r.items() if k != "map"}
            for r in rows
            if r["map"] == map
        ]
        line = []
        for r in mine:
            at = x(r["rows"])
            # Draw a spike where the peak rose above both samples around it.
            if r["peak"] > r["resident"] + MIB:
                line.append((at, memory(r["peak"] / MIB)))
            line.append((at, memory(r["resident"] / MIB)))
        p.line(line, style)
        p.line([(x(r["rows"]), pause(max(1e3, r["longest_ns"]))) for r in mine], style)
    p.write("growth-stacked" if stacked else "growth")


def scaling():
    """Throughput for every team size on the machine with the most cores."""
    machine = max(MACHINES.values(), key=lambda m: len(teams(m)))
    found = teams(machine)
    wide, tall, left = 214, 210, 58
    p = Plot(
        left + 4 * wide + 6,
        388,
        f"More workers on {machine.title}",
        "Million rows per second with 15 million entries. Each line up is four times as fast.",
    )
    p.key(left + 4 * wide - 230, 34, "IkeaHT", "a")
    p.key(left + 4 * wide - 100, 34, "Boost", "c")
    jobs = {
        "Look up, half present": {"op": "get", "frozen": "1", "hit": "50"},
        "Update": {"op": "add"},
        "Group, 5% new": {"op": "group", "hit": "95"},
        "Build": {"op": "build"},
    }
    y = scale(8, 8192, 124 + tall, 124)
    for i, (job, cell) in enumerate(jobs.items()):
        x0 = left + i * wide
        x = scale(1, int(found[-1]), x0 + 6, x0 + wide - 26)
        p.text(x0 + 6, 108, job)
        for tick in (8, 32, 128, 512, 2048, 8192):
            p.line([(x0, y(tick)), (x0 + wide - 18, y(tick))])
            if not i:
                p.text(x0 - 7, y(tick) + 5, f"{tick:,}", "key", "end")
        for n in ("1", "8", "32", found[-1]):
            if n in found:
                p.text(x(int(n)), 124 + tall + 20, n, "key", "middle")
        for map, style in (("boost", "c"), ("ikeaht", "a")):
            rates = [
                1000 / machine.get(map, entries="15000000", workers=n, **cell)
                for n in found
            ]
            points = [(x(int(n)), y(r)) for n, r in zip(found, rates, strict=True)]
            p.line(points, style)
            p.dots(points, style)
    p.text(left + 2 * wide - 10, 376, "Workers", "key", "middle")
    p.write("scaling")


def teams(machine):
    cell = {"op": "build", "entries": "15000000"}
    return [n for n in publish.TEAMS.split(",") if machine.has(**cell, workers=n)]


# ---- Tables ----


def markdown(head, rows):
    align = ["---" if i == 0 else "---:" for i in range(len(head))]
    return "\n".join(
        "| " + " | ".join(map(str, r)) + " |" for r in (head, align, *rows)
    )


def ns(value):
    return f"{value:.3g}" if value < 100 else f"{value:.0f}"


def pair(machine, field="ns", unit=1.0, **axes):
    return " / ".join(
        ns(machine.get(m, field, **axes) / unit) for m in ("ikeaht", "boost")
    )


def by_level(axis, levels, jobs, **fixed):
    """One row for each machine, job and team, one column for each level."""
    rows = []
    for machine in MACHINES.values():
        for name, cell in jobs.items():
            for workers in ("1", "8"):
                cells = [fixed | cell | {axis: v, "workers": workers} for v in levels]
                rows.append(
                    [
                        f"{machine.title} · {name} · {workers}",
                        *(pair(machine, **c) for c in cells),
                    ]
                )
    return rows


def sizes():
    """Every point in the overview, averaged over the same settings."""
    rows = []
    for machine in MACHINES.values():
        for job, cells in JOBS.items():
            for workers in ("1", "8"):
                row = [f"{machine.title} · {job} · {workers}"]
                for n in SIZES:
                    at = [c | {"entries": n, "workers": workers} for c in cells]
                    times = [
                        geometric_mean(machine.get(m, **c) for c in at)
                        for m in ("ikeaht", "boost")
                    ]
                    row.append(" / ".join(map(ns, times)))
                rows.append(row)
    return markdown(["Entries", *map(count, SIZES)], rows)


def presence():
    levels = ["0", "5", "25", "50", "75", "95", "100"]
    jobs = {"Look up": {"op": "get"}, "Update": {"op": "add"}, "Erase": {"op": "erase"}}
    rows = by_level("hit", levels, jobs, entries="3000000")
    return markdown(["Keys present", *(f"{v}%" for v in levels)], rows)


def calls():
    levels = ["1", "16", "256"]
    jobs = {
        f"{name} · {count(n)}": {"op": op, "entries": n}
        for name, op in (("Look up", "get"), ("Update", "add"))
        for n in ("25000", "3000000")
    }
    rows = by_level("window", levels, jobs)
    return markdown(["Keys per call", *(f"{int(v):,}" for v in levels)], rows)


def paths():
    levels = ["1", "4", "16", "64", "256", "4096"]
    jobs = {count(n): {"entries": n} for n in ("25000", "3000000")}
    rows = by_level("window", levels, jobs, op="walk", frozen="1")
    return markdown(
        ["Independent paths per worker", *(f"{int(v):,}" for v in levels)], rows
    )


def skew():
    levels = ["0", "30", "90"]
    jobs = {count(n): {"entries": n} for n in ("25000", "3000000")}
    rows = by_level("hot", levels, jobs, op="add")
    return markdown(["Updates sent to four keys", *(f"{v}%" for v in levels)], rows)


def width():
    rows = []
    for v in ("0", "1", "2", "4", "8"):
        cell = {"op": "build", "entries": "3000000", "value": v}
        label = {"0": "Row numbers", "1": "1 byte"}.get(v, f"{v} bytes")
        size = pair(RYZEN, "bytes", 3e6, **cell, workers="1")
        rows.append(
            [label, size, *(pair(RYZEN, **cell, workers=w) for w in ("1", "8"))]
        )
    return markdown(
        ["Values", "Bytes per entry", "ns, 1 worker", "ns, 8 workers"], rows
    )


def columns():
    rows = []
    for name, (label, groups) in COLUMNS.items():
        cell = {"op": "group", "entries": "2500000", "keys": name, "reserve": "0"}
        time = [pair(RYZEN, unit=0.4, **cell, workers=w) for w in ("1", "8")]
        space = [pair(RYZEN, "peak", MIB, **cell, workers=w) for w in ("1", "8")]
        rows.append([label, f"{groups:,}", *time, *space])
    head = [
        "Group by",
        "Groups",
        "ms, 1 worker",
        "ms, 8 workers",
        "Peak MiB, 1",
        "Peak MiB, 8",
    ]
    return markdown(head, rows)


def main():
    for stacked in (False, True):
        overview(stacked)
        growth(stacked)
    scaling()
    path = ROOT / "docs/Performance.md"
    tables = {
        f.__name__: f for f in (sizes, presence, calls, paths, skew, width, columns)
    }
    path.write_text(
        re.sub(
            r"(<!-- table: (\w+) -->\n).*?(?=<!-- end -->)",
            lambda m: m[1] + tables[m[2]]() + "\n",
            path.read_text(),
            flags=re.DOTALL,
        )
    )
    print("IkeaHT over Boost, the geometric mean over sizes")
    for machine in MACHINES.values():
        for job, cells in JOBS.items():
            line = f"  {machine.title:12} {job:9}"
            for workers in ("1", "8"):
                ratios = [
                    machine.ratio(*cells, entries=n, workers=workers) for n in SIZES
                ]
                line += f"  {workers}: " + " ".join(f"{r:5.2f}" for r in ratios)
                line += f"  mean {geometric_mean(ratios):.2f}"
            print(line)


if __name__ == "__main__":
    main()
