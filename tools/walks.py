# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Choose workloads independently of execution and measurement."""

import itertools
import json
import random
import re

PEERS = ("abseil", "f14", "abseil_prefetch", "f14_prefetch")
CONTROLS = {
    "slice": ["ikeaht", "boost"],
    "bfs": ["ikeaht", "frozen", "boost", "boost_cvisit", "boost_move"],
    "group": ["ikeaht", "boost"],
    "text": ["ikeaht", "frozen", "boost", "boost_cvisit", "boost_move"],
    "join": ["ikeaht", "frozen", "boost", "boost_cvisit", "boost_move"],
    "resize": ["keep", "rebuild"],
    "freeze": ["readers", "resize_first"],
    "growth": ["ikeaht", "boost"],
    "build": ["ikeaht", "boost"],
    "read": ["ikeaht", "frozen", "boost", "boost_cvisit"],
    "count": ["ikeaht", "boost", "boost_scalar"],
}
HANDOFF = {"freeze", "resize"}
SERVICE = HANDOFF | {"growth"}


def cpu_count(cell):
    n = cell["workers"]
    return max(n, cell.get("origin", 1)) if cell["job"] in HANDOFF else n


DEFAULTS = {
    "origin": [1],
    "workers": [1, 4, 8],
    "entries": [126371, 925399, 3122341],
    "requests": [1048561],
    "job": ["read", "count"],
    "hit": [0, 50, 95, 100],
    "skew": [0],
    "domain": ["spaced", "wide"],
    "width": [64, 128, 256],
    "depth": [4],
    "window": [128, 1024, 4096],
    "reserve": [100],
    "order": ["linear"],
    "pmu": [0],
    "probes": [256],
    "repeats": [1],
    "spacing": [1],
    "hot": [4],
    "phase": [0],
    "absent": [0],
    "stream": ["repeat"],
    "value_bytes": [0],
}
TEXT = {
    "documents": [256],
    "passages": [128],
    "record_bytes": [1024],
    "source": ["heldout", "excerpt"],
    "noise": [0],
    "support": [10],
    "normalize": ["during"],
    "dataset": ["demo"],
}
JOIN = {"labels": ["original"], "select": [10, 100], "submission": ["window"]}
BFS = {"root": ["hub", "sample"], "hops": [0]}
SLICE = {
    "task": ["read", "assign", "increment", "mixed"],
    "start": ["primed"],
    "pattern": ["random"],
    "period": [2048],
    "burst": [64],
}
AXES = DEFAULTS | TEXT | JOIN | BFS | SLICE
EXTRA = {"placement", "variant"}
COMMON = {"job", "workers", "width", "depth", "window", "pmu", "probes"}
APPLICATIONS = {
    "bfs": COMMON | BFS.keys() | {"labels", "dataset"},
    "text": COMMON | TEXT.keys(),
    "join": COMMON | JOIN.keys() | {"requests", "dataset", "order"},
    "group": COMMON | {"requests", "dataset", "order", "labels", "reserve"},
}


def axes(job):
    if job not in CONTROLS:
        raise ValueError(f"unknown job {job}")
    if job == "slice":
        return (
            (COMMON - {"width", "depth"})
            | SLICE.keys()
            | {
                "requests",
                "entries",
                "domain",
                "order",
                "reserve",
                "value_bytes",
                "hit",
            }
        )
    return APPLICATIONS.get(job, DEFAULTS.keys())


def fixed_hit(job, task=None):
    """Some inputs determine membership, even in a mixed read/write walk."""
    if job in SERVICE or job == "build":
        return 0
    if job == "count" or (job == "slice" and task == "increment"):
        return 100
    return None


def offers_hits(choices):
    return any(
        "hit" in axes(job) and fixed_hit(job, task) is None
        for job in choices.get("job", [])
        for task in choices.get("task", [None])
    )


def levels(k, v):
    if k in EXTRA or isinstance(AXES[k][0], str):
        return list(dict.fromkeys(v.split(",")))
    result = []
    for token in v.split(","):
        match = re.fullmatch(r"(\d+)\.\.(\d+)([+*])(\d+)", token)
        if match:
            low, high, op, stride = match.groups()
            x, y, n = int(low), int(high), int(stride)
            if x > y or not n or (op == "*" and (not x or n == 1)):
                raise ValueError(f"invalid grid {token}")
            while x <= y:
                result.append(x)
                if len(result) > 65536:
                    raise ValueError("too many grid levels")
                x = x + n if op == "+" else x * n
        else:
            result.append(int(token))
    return list(dict.fromkeys(result))


def design(a):
    choices = AXES.copy()
    if a.builds:
        choices["variant"] = list(a.builds)
    explicit = set()
    for arg in a.bounds:
        k, sep, v = arg.partition("=")
        if not sep or (k not in choices and k not in EXTRA) or not v or k in explicit:
            raise ValueError(f"unknown or empty axis {arg}")
        choices[k] = levels(k, v)
        explicit.add(k)
    active = EXTRA.union(*(axes(job) for job in choices["job"]))
    # The window alone specifies ordinary calls. Varying how selected
    # rows reach a join is an explicit comparison.
    if "submission" not in explicit:
        choices.pop("submission")
    if choices["job"] == ["slice"] and "workers" not in explicit:
        choices["workers"] = [1]
    if set(choices["job"]) <= HANDOFF:
        # A default resize needs a real team change and enough source
        # regions for every destination, including resize before freeze.
        if "entries" not in explicit:
            choices["entries"] = DEFAULTS["entries"][1:]
        if "resize" in choices["job"] and not {"workers", "origin"} & explicit:
            choices["workers"] = [w for w in DEFAULTS["workers"] if w != 1]
    if explicit - active:
        raise ValueError(
            f"axes unavailable for these jobs: {sorted(explicit - active)}"
        )
    choices = {k: v for k, v in choices.items() if k in active}
    for k in ("width", "probes"):
        if k in choices and not all(1 <= n <= 256 for n in choices[k]):
            raise ValueError(f"{k} must be in 1..256")
    if "depth" in choices and min(choices["depth"]) < 2:
        raise ValueError("depth must be at least 2")
    cross = a.cross.split(",") if a.cross else []
    if a.builds and "variant" not in cross:
        cross.append("variant")
    if not set(cross) <= choices.keys() or len(set(cross)) != len(cross):
        raise ValueError("unknown or repeated crossed axis")
    spec = {"choices": choices, "cross": cross}
    if a.balance:
        spec["balance"] = True
    if a.follow:
        key = a.follow
        if key == "hit" and not offers_hits(choices):
            raise ValueError("the selected workloads cannot vary hit rate")
        if (
            key not in choices
            or not isinstance(choices[key][0], int)
            or len(choices[key]) < 2
        ):
            raise ValueError(
                "--follow needs an ordered numeric axis with multiple levels"
            )
        if key not in cross:
            cross.append(key)
        spec["search"] = {
            "axis": key,
            "points": a.points,
            "goal": a.goal,
            "focus": a.focus,
        }
        if a.contrast:
            pair = a.contrast.split(",")
            if (
                len(pair) != 2
                or len(set(pair)) != 2
                or not set(pair) <= a.builds.keys()
            ):
                raise ValueError("--contrast requires two distinct named builds")
            spec["search"]["contrast"] = pair
    return spec


def anchors(spec, n, rng):
    """Keep balanced marginals across proposed walks. Validity still comes first."""
    rows = [{} for _ in range(n)]
    if spec.get("balance"):
        for key, options in spec["choices"].items():
            if key in spec["cross"] or len(options) == 1:
                continue
            for start in range(0, n, len(options)):
                for row, value in zip(
                    rows[start : start + len(options)],
                    rng.sample(options, len(options)),
                ):
                    row[key] = value
    return rows


def draw(spec, rng, anchor=None):
    choices = spec["choices"]
    cross = spec["cross"]
    base = {k: rng.choice(v) for k, v in choices.items() if k not in cross}
    if anchor:
        base.update(anchor)
    base["seed"] = rng.randint(1, 2**32 - 1)
    group = []
    for levels in itertools.product(*(choices[k] for k in cross)):
        cell = base | dict(zip(cross, levels))
        keep = axes(cell["job"]) | {"seed"} | EXTRA
        cell = {k: v for k, v in cell.items() if k in keep}
        if not 1 <= cell["workers"] <= 128:
            raise ValueError("expected 1..128 workers")
        if (hit := fixed_hit(cell["job"], cell.get("task"))) is not None:
            cell["hit"] = hit
        if cell["job"] == "slice":
            if cell["workers"] != 1:
                continue
            if cell["task"] != "assign":
                cell["start"] = "primed"
            if cell["task"] not in ("read", "mixed"):
                cell["requests"] = cell["entries"]
            if cell["task"] != "mixed":
                cell["burst"] = SLICE["burst"][0]
            if cell["task"] == "increment":
                cell["pattern"] = "random"
            if cell["pattern"] not in ("clustered", "phases"):
                cell["period"] = SLICE["period"][0]
            if cell not in group:
                group.append(cell)
            continue
        if cell["job"] in APPLICATIONS:
            if cell.get("order") == "linear":
                cell["order"] = "recorded"
            if cell not in group:
                group.append(cell)
            continue
        if cell.get("stream", "repeat") not in ("repeat", "independent"):
            raise ValueError("stream must be repeat or independent")
        if cell["job"] != "read" and "stream" in cell:
            cell["stream"] = "repeat"
        if (cell["job"] != "read" or cell["hit"] == 100) and "absent" in cell:
            cell["absent"] = 0
        if cell["job"] == "build" or cell["job"] in SERVICE:
            if cell["job"] == "resize" and cell["origin"] == cell["workers"]:
                continue
            cell.update(requests=cell["entries"], skew=0)
            for name in ("repeats", "spacing", "hot", "phase"):
                if name in cell:
                    cell[name] = DEFAULTS[name][0]
        if cell.get("repeats") == 1:
            cell["spacing"] = 1
        if not cell["skew"] and "hot" in cell:
            cell["hot"] = 4
            if cell.get("repeats") == 1:
                cell["phase"] = 0
        if cell not in group:
            group.append(cell)
    if not group:
        raise ValueError("empty walk, check worker counts and resize endpoints")
    rng.shuffle(group)
    return group


def explicit(path):
    raw = json.loads(path.read_text())
    if not isinstance(raw, list) or not raw:
        raise ValueError("expected a nonempty JSON list of cells or walks")
    groups = []
    for item in raw:
        group = item if isinstance(item, list) else [item]
        if not group:
            raise ValueError("empty explicit walk")
        for c in group:
            if not isinstance(c, dict) or "job" not in c:
                raise ValueError("expected a complete cell with job and seed")
            if c["job"] != "slice" and c["job"] not in APPLICATIONS:
                c.setdefault("origin", 1)
                c.setdefault("stream", "repeat")
                c.setdefault("value_bytes", 0)
            expected = axes(c["job"]) | {"seed"}
            if "submission" not in c:
                expected.discard("submission")
            if set(c) - EXTRA != expected:
                raise ValueError(
                    f"missing or extra exact fields {sorted((set(c) - EXTRA) ^ expected)}"
                )
            for k, v in c.items():
                kind = str if k in EXTRA else int if k == "seed" else type(AXES[k][0])
                if type(v) is not kind:
                    raise ValueError(f"invalid value for {k}")
        groups.append(group)
    return groups


def check_curve(group, spec, requested, controls):
    """Canonicalizing inactive axes can remove companions from some levels."""
    axis = spec["search"]["axis"]
    focus = spec["search"]["focus"]
    cross = [k for k in spec["cross"] if k != axis]
    levels = {}
    for cell in group:
        if axis not in cell or any(k not in cell for k in cross):
            raise ValueError(f"--follow {axis} needs the same axes on every job")
        support = levels.setdefault(cell[axis], set())
        key = tuple(cell[k] for k in cross)
        support.update(
            (key, arm)
            for arm in arms(cell, requested, controls)
            if not focus or arm == focus
        )
    if len(levels) < 2:
        raise ValueError(f"--follow {axis} needs two distinct levels in every walk")
    first = next(iter(levels))
    for level, support in levels.items():
        if not support:
            raise ValueError(f"no measurements for {focus} at {axis}={level}")
        if support != levels[first]:
            control, arm = min(support ^ levels[first], key=str)
            settings = " ".join([arm, *(f"{k}={v}" for k, v in zip(cross, control))])
            raise ValueError(
                f"--follow {axis} needs the same controls at {first} and {level}. "
                f"Run {settings} separately or choose a common --focus"
            )


def plan(a, seed, folder):
    spec, walks, roles = coordinates(a, seed, folder)
    if a.arms:
        for group in walks:
            for cell in group:
                supported = arms(cell, None, a.controls)
                if cell["job"] == "slice":
                    supported = [*supported, *PEERS]
                for name in a.arms.split(","):
                    if name not in supported:
                        raise ValueError(
                            f"{name} unavailable for {cell['job']} with "
                            f"workers={cell['workers']} window={cell['window']}. "
                            f"Choose from {','.join(supported)}"
                        )
    named = {c["variant"] for g in walks for c in g if "variant" in c}
    # A recorded comparison already defines its participants. Let
    # --plan inspect it without paths, but never silently omit a build.
    if named and (a.builds or not a.plan) and named != a.builds.keys():
        raise ValueError(
            f"expected matching --build NAME=PATH for variants {sorted(named)}"
        )
    if a.builds and not named:
        rng = random.Random(seed)
        walks = [
            [
                dict(c, variant=v)
                for c in g
                for v in rng.sample(list(a.builds), len(a.builds))
            ]
            for g in walks
        ]
        if not spec.get("exact"):
            spec["choices"]["variant"] = list(a.builds)
            spec["cross"].append("variant")
    if a.builds:
        # Keep the shuffled variants of one workload adjacent. A long
        # unrelated cell in between can change the machine's conditions.
        for i, group in enumerate(walks):
            if roles[i] not in ("draw", "fresh"):
                continue
            paired = {}
            for c in group:
                signature = tuple((k, v) for k, v in c.items() if k != "variant")
                paired.setdefault(signature, []).append(c)
            walks[i] = list(itertools.chain.from_iterable(paired.values()))
    if "search" in spec:
        for role, group in zip(roles, walks):
            if role in {"draw", "fresh"}:
                check_curve(group, spec, a.arms, a.controls)
    # A short run gets at least one opportunity to challenge the replay.
    # Preserve the input order for exact replay and full captures.
    if a.seconds and "fresh" in roles and "retained" in roles:
        i = roles.index("fresh")
        j = 0 if roles[0] == "fresh" else 1
        walks[i], walks[j] = walks[j], walks[i]
        roles[i], roles[j] = roles[j], roles[i]
    return spec, walks, roles


def coordinates(a, seed, folder):
    rng = random.Random(seed)
    if a.exact:
        groups = explicit(a.exact)
        return {"exact": True}, groups, ["exact"] * len(groups)
    if not a.replay:
        spec = design(a)
        initial = anchors(spec, a.walks, rng)
        return spec, [draw(spec, rng, point) for point in initial], ["draw"] * a.walks
    prior = json.loads((folder(a.replay) / "manifest.json").read_text())
    if a.samples is None:
        a.samples = prior.get("samples")
        if type(a.samples) is not int or a.samples < 1:
            raise ValueError("missing or invalid replay sample count, set --samples")
    if not a.cpus:
        a.cpus = prior.get("cpu_order")
    if not a.arms:
        a.arms = prior["arms"]
        if not a.arms and prior.get("controls") != a.controls:
            raise ValueError(
                "comparison defaults changed. Choose --arms for a new comparison "
                "or use the recorded harness to reproduce the original"
            )
    spec = prior["design"]
    prior_walks = prior["walks"][: prior["complete"]]
    unknown = set(spec.get("choices", {})).difference(AXES, EXTRA)
    unknown.update(
        key
        for walk in prior_walks
        for cell in walk
        for key in cell
        if key not in AXES and key not in EXTRA and key != "seed"
    )
    if unknown:
        raise ValueError(
            f"unrecognized replay axes {sorted(unknown)}. Use the original driver"
        )
    if not prior_walks:
        raise ValueError("no complete walks to replay")
    count = len(prior_walks) if a.confirm else int(len(prior_walks) * a.fresh + 0.5)
    replace = set(rng.sample(range(len(prior_walks)), count))
    known = {c["seed"] for g in prior_walks for c in g}
    known.update(prior.get("previous_seeds", []))
    exact = spec.get("exact")
    if exact:
        spec = {"exact": True}
    walks = []
    roles = []
    # An exact design can pair one placement across several walks.
    # Refresh the placement once so confirmation keeps those pairs.
    replacements = {}
    refresh = iter(anchors(spec, 0 if a.confirm or exact else count, rng))
    for i, group in enumerate(prior_walks):
        if i not in replace:
            roles.append("retained")
        elif a.confirm or exact:
            roles.append("confirmation")
            for c in group:
                if c["seed"] not in replacements:
                    placement = rng.randint(1, 2**32 - 1)
                    while placement in known:
                        placement = rng.randint(1, 2**32 - 1)
                    known.add(placement)
                    replacements[c["seed"]] = placement
            group = [dict(c, seed=replacements[c["seed"]]) for c in group]
        else:
            roles.append("fresh")
            anchor = next(refresh)
            while group[0]["seed"] in known:
                group = draw(spec, rng, anchor)
            known.add(group[0]["seed"])
        walks.append(group)
    return spec, walks, roles


def arms(c, requested, controls):
    if requested:
        return requested.split(",")
    if not controls:
        raise ValueError("use the recorded harness for unnamed comparison defaults")
    names = controls[c["job"]]
    if c["job"] in {"read", "join", "text", "bfs"} and c["workers"] == 1:
        return [k for k in names if k not in {"boost_cvisit", "boost_move"}]
    if c["job"] == "count" and (c["workers"] == 1 or c["window"] == 1):
        return [k for k in names if k != "boost_scalar"]
    return names
