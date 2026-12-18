# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Probe an ordered grid while keeping the crossed controls paired."""

import itertools
import random
from collections import defaultdict
from math import log


def summarize(rows, companion, focus=None, contrast=None):
    """Describe each matched curve in log space, including arm reversals."""
    result = {}
    builds = defaultdict(list)
    for r in rows:
        arm = r["strategy"]
        if focus and focus != arm:
            continue
        key = tuple(r[k] for k in companion) + (arm,)
        if key in result:
            raise ValueError(f"duplicate support for adaptive walk {key}")
        costs = {"ns": log(r["ns"])}
        for k, v in r.items():
            if k.startswith("vs_") and k != "vs_" + arm:
                costs[k] = log(v)
        result[key] = (costs, max(0.02, min(0.5, r["mad"])))
        if "variant" in companion:
            family = tuple(r[k] for k in companion if k != "variant") + (arm,)
            builds[family].append(r)
    if not result:
        raise ValueError(f"no measurements for {focus}")
    if contrast:
        result.clear()
    # Physical ablations run in separate processes. Two arms can
    # change places before either moves much in absolute terms.
    for family, members in builds.items():
        ordered = sorted(members, key=lambda x: x["variant"])
        for x, y in itertools.combinations(ordered, 2):
            if x.get("trace") != y.get("trace") or x.get("oracle") != y.get("oracle"):
                raise ValueError("adaptive comparison crossed different inputs")
            if contrast and {x["variant"], y["variant"]} != set(contrast):
                continue
            pair = (family, x["variant"], y["variant"])
            result[pair] = (
                {"vs_build": log(x["ns"] / y["ns"])},
                max(0.02, x["mad"] + y["mad"]),
            )
    if contrast and (not result or len(result) != len(builds)):
        raise ValueError("missing adaptive comparison build")
    return result


def signal(a, b):
    # A branch with a much noisier second point can suggest a knee.
    # Require the contrast to clear the noise of both endpoints.
    magnitude = 0.0
    switch = False
    for key in a.keys() & b.keys():
        x, s = a[key]
        y, t = b[key]
        for metric in x.keys() & y.keys():
            noise = 2 * (s + t)
            magnitude = max(magnitude, abs(x[metric] - y[metric]) - noise)
            if (
                metric.startswith("vs_")
                and x[metric] * y[metric] < 0
                and min(abs(x[metric]), abs(y[metric])) > noise / 2
            ):
                switch = True
    return magnitude, switch


class Search:
    """Choose one level at a time. Observations must share the same controls."""

    def __init__(self, count, points, goal="change", reverse=False, seed=0):
        if count < 2 or points < 2:
            raise ValueError("an adaptive walk needs at least two levels and probes")
        self.count = count
        self.limit = min(points, count)
        self.goal = goal
        self.reverse = reverse
        self.rng = random.Random(seed)
        self.data = {}
        self.stride = 1

    def choose(self):
        index, reason = self._choose()
        return (self.count - 1 - index if self.reverse else index), reason

    def observe(self, index, summary):
        if self.reverse:
            index = self.count - 1 - index
        if index in self.data:
            raise ValueError("already visited this level")
        if self.data and summary.keys() != self.data[0].keys():
            raise ValueError(
                "adaptive comparisons require the same controls at every level"
            )
        self.data[index] = summary

    def _choose(self):
        n = self.count - 1
        visited = len(self.data)
        if visited >= self.limit:
            raise ValueError("search budget exhausted")
        if not visited:
            return 0, "endpoint"
        if visited == 1:
            return n, "endpoint"
        if self.goal == "even":
            return round(n * (visited - 1) / (self.limit - 1)), "space"
        indices = sorted(self.data)
        gaps = [(i, j) for i, j in itertools.pairwise(indices) if j > i + 1]
        widest = max(gaps, key=lambda p: p[1] - p[0])
        if self.goal == "balanced" and (visited + 1) % 5 == 0:
            # Keep some visibility into the quiet side of a crossover.
            # Vary the anchor across walks to expose isolated pockets.
            i, j = widest
            margin = max(1, (j - i) // 4)
            return self.rng.randint(i + margin, j - margin), "explore"
        if self.goal == "speed":
            # Broad anchors before refining near the most competitive
            # region of any curve. A low observation alone is not proof.
            if visited < max(3, (self.limit + 1) // 2):
                return sum(widest) // 2, "space"
            best = {
                k: min(d[k][0]["ns"] for d in self.data.values())
                for k in self.data[0]
                if "ns" in self.data[0][k][0]
            }

            def interest(pair):
                regret = min(
                    self.data[i][k][0]["ns"] - best[k] for i in pair for k in best
                )
                return log(pair[1] - pair[0]) - 5 * regret

            return sum(max(gaps, key=interest)) // 2, "refine"

        def score(pair):
            i, j = pair
            amount, switch = signal(self.data[i], self.data[j])
            return (switch, amount, j - i)

        gap = max(gaps, key=score)
        switch, amount, _span = score(gap)
        if switch or amount > 0.06:
            self.stride = 1
            return sum(gap) // 2, "crossover" if switch else "change"
        # Allocate some of the budget to unseen territory. Gallop
        # through smooth spans, periodically resetting on a large gap.
        if visited == self.limit - 1 or (
            visited % 4 == 0 and widest[1] - widest[0] > 2 * self.stride
        ):
            return sum(widest) // 2, "space"
        first, last = widest
        step = min(self.stride, last - first - 1)
        self.stride = 2 * step
        return first + step, "gallop"


def follow(group, spec, measure):
    """Call measure for all companions at one level before selecting another."""
    options = spec["search"]
    axis = options["axis"]
    levels = sorted({c[axis] for c in group})
    companions = [k for k in spec["cross"] if k != axis]
    seed = group[0]["seed"]
    search = Search(
        len(levels), options["points"], options["goal"], bool(seed % 2), seed
    )
    choices = []
    for _ in range(search.limit):
        i, reason = search.choose()
        level = levels[i]
        rows = []
        for c in group:
            if c[axis] == level:
                rows.extend(measure(c))
        search.observe(
            i, summarize(rows, companions, options["focus"], options.get("contrast"))
        )
        choices.append({"value": level, "why": reason})
    return {"axis": axis, "offered": levels, "selected": choices}
