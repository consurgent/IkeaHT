# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Compare a decision inside complete walks. All speedups favor the alternative above one."""

import argparse
import itertools
import json
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass
from math import log, log1p
from pathlib import Path
from statistics import geometric_mean as mean
from statistics import median

import survey
from compare import coordinates
from walks import arms as arm_order
from walks import fixed_hit, offers_hits


def group(rows, key):
    groups = defaultdict(list)
    for r in rows:
        groups[key(r)].append(r)
    return groups


def names(text):
    return tuple(text.split(",")) if text else ()


def settings(values):
    return ", ".join(f"{key}={value}" for key, value in values)


def choose(where, r):
    return all(str(r.get(k)) in values for k, values in where.items())


@dataclass
class Pair:
    """One exact contrast with the controls still attached."""

    config: dict
    arm: str
    x: dict
    y: dict
    ratio: float
    noise: float
    movement: float = 1.0

    @property
    def start_gap(self):
        return max(
            self.x.get("max_start_fraction", 0), self.y.get("max_start_fraction", 0)
        )

    def sign(self, floor):
        margin = max(log1p(floor), 2 * log1p(self.noise))
        return 1 if log(self.ratio) > margin else -1 if log(self.ratio) < -margin else 0


def same_boundary(x, y):
    a, b = x.get("build_call"), y.get("build_call")
    if a == b:
        return True
    # Within one growth cell, both maps return control after the same
    # inputs. Boost assigns them immediately. Keep cross-file replay
    # strict, including captures that predate submission labels.
    if x["cell"] != y["cell"]:
        return False
    calls = {x["strategy"]: a, y["strategy"]: b}
    return calls in (
        {"ikeaht": "queued", "boost": "individual"},
        {"ikeaht": "span", "boost": "loop"},
    )


def match(m, rows, vary, base, where, controls=()):
    """Cross-file comparisons use ratios of medians. Sample indices only pair within one file."""
    rejected = Counter()
    groups = defaultdict(dict)
    index = {(r["walk"], r["cell"], r["strategy"]): r for r in rows}
    if not rows:
        return [], rejected
    if len(index) != len(rows):
        raise ValueError("duplicate arm in a cell")
    if len(names(base)) != len(vary) or not vary or len(set(vary)) != len(vary):
        raise ValueError("use one base level for each distinct comparison axis")
    if set(vary) & set(where):
        raise ValueError("a filter would remove part of the comparison")
    if controls and ("strategy" in vary or len(set(controls)) != len(controls)):
        raise ValueError("use distinct controls across cells of the same caller")
    levels = set()
    for r in rows:
        if not choose(where, r):
            continue
        cell = coordinates(m, r) | {"strategy": r["strategy"]}
        if not set(vary) <= cell.keys():
            continue
        fixed = tuple(sorted((k, v) for k, v in cell.items() if k not in vary))
        name = ",".join(str(cell[k]) for k in vary)
        key = (r["walk"], fixed)
        if name in groups[key]:
            raise ValueError(f"ambiguous support in walk {key[0]} for {name}")
        groups[key][name] = r
        levels.add(name)
    if base not in levels:
        raise ValueError(f"no base {base} in selected rows")
    if levels == {base}:
        raise ValueError("no other level in selected rows")
    result = []
    for (_, fixed), arms in groups.items():
        if base not in arms:
            rejected["no base"] += len(arms)
            continue
        x = arms[base]
        if len(arms) == 1:
            rejected["base only"] += 1
        for arm, y in arms.items():
            if arm == base:
                continue
            if "window" not in vary and not same_boundary(x, y):
                rejected["different submission calls"] += 1
                continue
            if x.get("trace") != y.get("trace") or x.get("oracle") != y.get("oracle"):
                rejected["different traces"] += 1
                continue
            if not set(vary) & {"placement", "workers", "origin"} and x.get(
                "cpus"
            ) != y.get("cpus"):
                rejected["different CPU placement"] += 1
                continue
            if x["cell"] == y["cell"]:
                ratio = y["vs_" + x["strategy"]]
                noise = y.get("mad_" + x["strategy"], x["mad"] + y["mad"])
            else:
                ratio = x["ns"] / y["ns"]
                noise = x["mad"] + y["mad"]
            movement = []
            if (
                controls
                and vary != ("variant",)
                and (x.get("trace") is None or x.get("cpus") != y.get("cpus"))
            ):
                raise ValueError(
                    "control adjustment needs the same recorded inputs and placement"
                )
            for strategy in controls:
                if strategy == x["strategy"]:
                    raise ValueError(
                        "the measured arm cannot control itself, filter strategy=..."
                    )

                def get(r, strategy=strategy):
                    t = index.get((r["walk"], r["cell"], strategy))
                    if not t:
                        raise ValueError(
                            f"missing named control {strategy} in walk {r['walk']}"
                        )
                    if any(t.get(k) != r.get(k) for k in ("trace", "oracle", "cpus")):
                        raise ValueError(
                            f"{strategy} control did different work or ran elsewhere"
                        )
                    return t

                movement.append(get(x)["ns"] / get(y)["ns"])
            result.append(
                Pair(
                    dict(fixed),
                    arm,
                    x,
                    y,
                    ratio,
                    noise,
                    mean(movement) if movement else 1.0,
                )
            )
    return result, rejected


def speed(rows):
    return mean(p.ratio for p in rows)


def placements(rows):
    return group(rows, lambda p: p.config["seed"])


def quantity(n, unit):
    return f"{n} {unit}{'' if n == 1 else 's'}"


def describe(rows, floor, adjust=False):
    speeds = [speed(g) for g in placements(rows).values()]
    signs = Counter(p.sign(floor) for p in rows)
    costs = []
    for side in ("x", "y"):
        costs.append(
            "/".join(
                f"{mean(getattr(p, side)[k] for p in rows):.3g}"
                for k in ("ns", "cpu_ns")
            )
        )
    label = f"{speed(rows):.3f}×"
    if adjust:
        move = mean(p.movement for p in rows)
        label += f" ({move:.3f}× control, {speed(rows) / move:.3f}× adjusted)"
    label += (
        f"  {quantity(len(rows), 'pair')}, {quantity(len(speeds), 'seed')} "
        f"[{min(speeds):.2f}, {max(speeds):.2f}], +{signs[1]} ?{signs[0]} −{signs[-1]}"
    )
    label += f"  {' → '.join(costs)} ns/CPU"
    if all(p.x.get("boxes") and p.y.get("boxes") for p in rows):
        waits = [
            median(
                getattr(p, side)["blocked"] / getattr(p, side)["boxes"] for p in rows
            )
            for side in ("x", "y")
        ]
        label += f"  {waits[0]:.3g} → {waits[1]:.3g} waits/box"
    return label


def facets(rows):
    # Avoid mining identities such as placement seeds or unique sizes.
    keys = set.intersection(*(set(p.config) for p in rows)) - {"seed", "pmu"}
    return sorted(k for k in keys if 1 < len({p.config[k] for p in rows}) <= 12)


def discoveries(rows, floor):
    """Rank regions supported by several placements. An interaction must add to both parents."""
    axes = facets(rows)
    effects = {(): log(speed(rows))}
    leads = {}
    for n in (1, 2):
        for fields in itertools.combinations(axes, n):
            for key, subset in group(
                rows, lambda p, fields=fields: tuple((k, p.config[k]) for k in fields)
            ).items():
                effect = effects[key] = log(speed(subset))
                if "hot" in fields and all(p.config.get("skew") == 0 for p in subset):
                    continue
                seeds = placements(subset)
                if len(seeds) < 3:
                    continue
                if min(
                    abs(effect - effects[parent])
                    for parent in itertools.combinations(key, n - 1)
                ) < log1p(floor):
                    continue
                sign = 1 if effect > 0 else -1
                supported = sum(
                    sign * log(speed(g)) > log1p(floor) for g in seeds.values()
                )
                if supported < max(3, 0.75 * len(seeds)):
                    continue
                if sum(p.sign(floor) == sign for p in subset) < len(subset) / 2:
                    continue
                # Aliases (e.g. hot pool size with skew disabled) are one observation.
                support = tuple((p.x["walk"], p.x["cell"], p.y["cell"]) for p in subset)
                leads.setdefault(
                    support, (sign, abs(effect) * len(subset) ** 0.5, key, subset)
                )
    return sorted(leads.values(), key=lambda x: (-x[1], x[2]))


def crossings(rows, floor):
    """Only bracket a switch within the same walk with every other coordinate fixed."""
    result = defaultdict(list)
    for k in sorted(set.intersection(*(set(p.config) for p in rows)) - {"seed", "pmu"}):
        if not all(type(p.config[k]) is int for p in rows):
            continue
        strata = group(
            rows,
            lambda p, k=k: (
                p.x["walk"],
                tuple((key, v) for key, v in p.config.items() if key != k),
            ),
        )
        for g in strata.values():
            for a, b in itertools.pairwise(sorted(g, key=lambda p: p.config[k])):
                if a.sign(floor) * b.sign(floor) < 0:
                    result[(k, a.config[k], b.config[k], b.sign(floor))].append((a, b))
    return sorted(
        result.items(),
        key=lambda x: (-len({a.config["seed"] for a, _ in x[1]}), -len(x[1]), x[0]),
    )


def aliases(cells):
    """Find levels observed together on every visit, even after marginal balancing."""
    if not cells:
        return []
    axes = set.intersection(*(set(c) for c in cells)) - {"seed", "job", "pmu"}
    support = defaultdict(list)
    for k in sorted(axes):
        indexes = group(range(len(cells)), lambda i, k=k: cells[i][k])
        if 1 < len(indexes) <= 12:
            for v, observed in indexes.items():
                if len({cells[i]["seed"] for i in observed}) >= 2:
                    support[tuple(observed)].append((k, v))
    return sorted(names for names in support.values() if len(names) > 1)


def coverage(name, m):
    count = m["complete"]
    walks = m["walks"][:count]
    roles = Counter(m.get("roles", ["unknown"] * count)[:count])
    visits = sum(map(len, walks))
    current = {c["seed"] for g in walks for c in g}
    reused = len(current.intersection(m.get("previous_seeds", [])))
    planned = m.get("planned", len(walks))
    print(
        f"{name} · {count}/{quantity(planned, 'walk')} {settings(roles.items())} · "
        f"{quantity(visits, 'cell')} · {quantity(len(current), 'placement seed')} "
        f"({reused} known from parents) · {quantity(m['samples'], 'rotation')}"
    )
    if "interrupted" in m:
        stop = m["interrupted"]
        print(
            f"INCOMPLETE · {stop['file']} after {len(stop['visited'])}/{len(stop['planned'])} offered cells in this walk, excluded\n{stop['error']}"
        )
    together = aliases([c for g in walks for c in g])
    if together:
        print(f"  {len(together)} confounded level sets · always observed together")
        for values in together[:4]:
            print(f"    {settings(values)}")

    def visited(key):
        return {
            c[key]
            for g in walks
            for c in g
            if key in c and (key != "hit" or fixed_hit(c["job"], c.get("task")) is None)
        }

    offered_axes = m["design"].get("choices", {})
    for k, offered in offered_axes.items():
        if len(offered) < 2 or k == m["design"].get("search", {}).get("axis"):
            continue
        if k == "hit" and not offers_hits(offered_axes):
            continue
        missing = set(offered) - visited(k)
        if missing:
            print(
                f"  {k} · {len(missing)}/{len(offered)} offered levels unseen {sorted(missing)[:10]}"
            )
    if m["design"].get("search"):
        axis = m["design"]["search"]["axis"]
        levels = visited(axis)
        unvisited = set(m["design"]["choices"][axis]) - levels
        print(
            f"adaptive {axis} · {len(levels)} levels visited, {len(unvisited)} unseen {sorted(unvisited)[:12]}"
        )


def shape(p, *, across=False):
    coords = tuple((k, v) for k, v in p.config.items() if k != "seed")
    calls = p.x.get("build_call"), p.y.get("build_call")
    if across:
        return p.arm, coords, calls
    return p.arm, coords, calls, p.x.get("cpus"), p.y.get("cpus")


def hashes(run):
    return {
        k: [d["sha256"] for d in files] for k, files in run.get("datasets", {}).items()
    }


def same_protocol(a, b):
    if any(a.get(k) != b.get(k) for k in ("samples", "controls")):
        return False
    if a.get("arms") == b.get("arms"):
        return True
    # One runner can spell out the default rotation. Check the actual
    # order in every cell, including conditional join and group arms.
    if not a.get("controls"):
        return False
    return all(
        arm_order(cell, a.get("arms"), a["controls"])
        == arm_order(cell, b.get("arms"), b["controls"])
        for run in (a, b)
        for walk in run["walks"]
        for cell in walk
    )


def transfer_id(p):
    if p.x.get("trace") is None:
        raise ValueError("transfer needs a recorded workload digest in each cell")
    return shape(p, across=True), p.config["seed"], p.x["trace"], p.x.get("oracle")


def verify_transfer(m, pairs, target, again):
    # Keep whole walks. A bag of cells could hide a contrast between
    # different placements or silently conflate independent anchors.
    def support(data):
        return Counter(
            frozenset(Counter(map(transfer_id, subset)).items())
            for subset in group(data, lambda p: p.x["walk"]).values()
        )

    if hashes(m) != hashes(target) or not same_protocol(m, target):
        raise ValueError("transfer changed data, participants or sample count")
    if not pairs or support(pairs) != support(again):
        raise ValueError("transfer needs the same walks, seeds, traces and answers")


def environment(name, m, rows):
    host = m.get("host", {})
    topology = m.get("topology", {})
    model = topology.get("model") or host.get("machine", "?")
    pins = sorted({r.get("cpus", "?") for r in rows})
    build = m.get("binary", {})
    ids = {build} if isinstance(build, str) else set(build.values())
    print(
        f"  {name} · {host.get('system', '?')} · {model} · "
        f"CPU order {' / '.join(pins[:3])}{' …' if len(pins) > 3 else ''} · "
        f"binary {', '.join(sorted(i[:10] for i in ids))}"
    )
    for level in ("l2", "l3"):
        sizes = {r[level + "_bytes"] for r in rows if r.get(level + "_bytes")}
        possible = topology.get(level + "_choices", [])
        if sizes or possible:
            label = "possible" if possible else "exposed"
            print(
                f"    {label} {level.upper()} MiB · "
                + ", ".join(f"{v / 2**20:.3g}" for v in sorted(sizes or possible))
            )


def verify(m, pairs, check, again):

    def support(data):
        return Counter(
            frozenset(Counter(map(shape, subset)).items())
            for subset in placements(data).values()
        )

    if not pairs or support(pairs) != support(again):
        raise ValueError("confirmation needs the same matched support")
    if (
        hashes(m) != hashes(check)
        or not same_protocol(m, check)
        or any(m.get(k) != check.get(k) for k in ("topology", "host", "binary"))
    ):
        if m.get("samples") != check.get("samples"):
            raise ValueError(
                f"confirmation changed --samples from {m.get('samples')} to {check.get('samples')}. "
                "Omit --samples on replay to inherit the original count"
            )
        raise ValueError(
            "confirmation changed inputs, hardware, controls or executable"
        )
    if placements(pairs).keys() & placements(again).keys() or any(
        p.config["seed"] in m.get("previous_seeds", []) for p in again
    ):
        raise ValueError("confirmation reuses placement seeds")
    if set(check.get("roles", [])) != {"confirmation"}:
        raise ValueError("use --replay ... --confirm for a held-out check")


def choices(rows, offered, again=(), *, across=False):
    """Train on one draw. Price exactly those choices on a second draw."""

    def contexts(points):
        fixed = group(points, lambda p: (p.x["walk"], tuple(p.config.items())))
        for g in fixed.values():
            options = {p.arm: p for p in g if p.arm in offered}
            if set(options) != set(offered):
                raise ValueError(f"incomplete choice set in walk {g[0].x['walk']}")
            yield options

    def best(scenarios):
        return max(offered, key=lambda a: speed([g[a] for g in scenarios]))

    cases = list(contexts(rows))
    overall = best(cases)

    def setting(c):
        return shape(c[overall], across=across)[1:]

    preferred = {key: best(g) for key, g in group(cases, setting).items()}
    winners = [max(g.values(), key=lambda p: p.ratio) for g in cases]
    fixed = [g[overall] for g in cases]
    next_cases = list(contexts(again))
    held = [g[preferred[setting(g)]] for g in next_cases]
    held_fixed = [g[overall] for g in next_cases]
    return winners, fixed, held, held_fixed


def potential(rows, offered, again, floor, across=False):
    winners, fixed, held, held_fixed = choices(rows, offered, again, across=across)
    support = Counter(p.arm for p in winners)
    gains = sum(p.sign(floor) > 0 for p in winners)
    result = f"{len(winners)} cases, {len(placements(winners))} seeds · best fixed {fixed[0].arm} {speed(fixed):.3f}×"
    result += f" · per case {speed(winners):.3f}× ({gains} above noise)"
    if held:
        label = "target" if across else "held out"
        result += (
            f" · {label} fixed {speed(held_fixed):.3f}×, by setting {speed(held):.3f}×"
        )
        if across:
            _, local, _, _ = choices(again, offered)
            result += f", local best fixed {local[0].arm} {speed(local):.3f}×"
    return result + " · observed winners " + settings(support.most_common())


def details(rows, floor, adjust, independent, across):
    identify = transfer_id if across else shape
    label = "target" if across else "check"

    def counterpart(subset):
        cases = {identify(p) for p in subset}
        return [p for p in independent if identify(p) in cases]

    def headline(subset):
        suffix = ""
        if independent:
            again = counterpart(subset)
            if across:
                return (
                    describe(subset, floor, adjust)
                    + " · target "
                    + describe(again, floor, adjust)
                )
            suffix = f" · check {speed(again):.3f}× on {len(placements(again))} seeds"
            if adjust:
                suffix += (
                    f" ({speed(again) / mean(p.movement for p in again):.3f}× adjusted)"
                )
        return describe(subset, floor, adjust) + suffix

    print(headline(rows))
    if adjust:
        moved = [p for p in rows if abs(log(p.movement)) > log1p(floor)]
        if moved:
            p = max(moved, key=lambda p: abs(log(p.movement)))
            print(
                f"  control drift above {floor:.1%} on {len(moved)}/{len(rows)} pairs · "
                f"largest {p.movement:.3f}× in walk {p.y['walk']} cells {p.x['cell']}→{p.y['cell']}, "
                f"raw {p.ratio:.3f}×, adjusted {p.ratio / p.movement:.3f}×"
            )
    regular = [p for p in rows if p.start_gap < 0.1]
    if len(regular) < len(rows):
        suffix = (
            f", sensitivity on the other pairs {speed(regular):.3f}×" if regular else ""
        )
        print(
            f"  start spread ≥10% of wall in at least one rotation on {len(rows) - len(regular)}/{len(rows)} pairs{suffix}"
        )
    leads = discoveries(rows, floor)
    for direction, event in [(1, "gain"), (-1, "loss")]:
        for _, _, condition, subset in [r for r in leads if r[0] == direction][:2]:
            print(f"  possible {event} · {settings(condition)} · {headline(subset)}")
    for (field, lo, hi, direction), g in crossings(rows, floor)[:3]:
        a, b = zip(*g)
        jump = f"{speed(a):.3f}× → {speed(b):.3f}×"
        if independent:
            jump += f" · {label} {speed(counterpart(a)):.3f}× → {speed(counterpart(b)):.3f}×"
        print(
            f"  switch · {field} {lo}…{hi} · {jump} on "
            f"{quantity(len(g), 'matched bracket')}, {quantity(len(placements(a)), 'seed')}"
        )
    for direction, label in [(1, "strongest gain"), (-1, "strongest loss")]:
        support = [p for p in rows if p.sign(floor) == direction]
        if support:
            p = max(support, key=lambda p: direction * log(p.ratio))
            print(
                f"  {label} · {p.ratio:.3f}× walk {p.y['walk']} cells {p.x['cell']}→{p.y['cell']} seed {p.config['seed']}, max start spread {p.start_gap:.1%}"
            )


def compare(args):
    where = {}
    across = bool(args.transfer)
    for expression in args.filters:
        key, sep, text = expression.partition("=")
        if not sep or not text or key in where:
            raise ValueError("use distinct KEY=VALUE filters")
        where[key] = names(text)

    def read(name):
        root = survey.folder(name)
        m = json.loads((root / "manifest.json").read_text())
        coverage(name, m)
        rows = survey.summarize(root, m, args.metrics)
        if across:
            environment(name, m, rows)
        pairs, excluded = match(m, rows, args.vary, args.base, where, args.controls)
        if excluded:
            print("Unmatched · " + settings(excluded.items()))
        if not pairs:
            raise ValueError("no matched observations")
        return m, pairs

    m, pairs = read(args.name)

    def diagnostics(rows, label=""):
        for key in args.metrics:
            samples = []
            for side in ("x", "y"):
                present = [getattr(p, side).get(key) for p in rows]
                values = [v for v in present if v is not None]
                if not all(isinstance(v, (int, float)) for v in values):
                    raise ValueError(f"{key} is not a numeric metric")
                samples.append(
                    f"{median(values):.4g} [{min(values):.4g}, {max(values):.4g}] ({len(values)})"
                    if values
                    else "unavailable"
                )
            print(f"    {label}{key} median [min, max] (cells) · {' → '.join(samples)}")

    independent = []
    if args.check:
        later, independent = read(args.check)
        if later.get("parent") != args.name:
            raise ValueError(f"--check expects a confirmation of {args.name}")
        verify(m, pairs, later, independent)
    if across:
        later, independent = read(args.transfer)
        verify_transfer(m, pairs, later, independent)
        print(
            "Exact workload transfer · ratios against each local base. Hardware, code and placement may all differ."
        )
    for key in args.metrics:
        if all(key not in r for p in pairs + independent for r in (p.x, p.y)):
            raise ValueError(f"unknown or unavailable metric {key} in the matched rows")
    if not all(set(args.by) <= p.config.keys() for p in pairs):
        raise ValueError("group only on fixed coordinates present in every pair")
    if args.output:
        captures = [(args.name, pairs)]
        if across:
            captures.append((args.transfer, independent))
        with args.output.open("x") as f:
            survey.report(
                [
                    {
                        "capture": name,
                        "alternative": p.arm,
                        "speedup": p.ratio,
                        "dispersion": p.noise,
                        "control_speedup": p.movement if args.controls else None,
                        **{"base_" + k: v for k, v in p.x.items()},
                        **p.y,
                    }
                    for name, points in captures
                    for p in points
                ],
                f,
            )
    print(
        f"Comparing {','.join(args.vary)} against {args.base}. Above 1 favors the alternative."
    )
    print(
        "Cell geometric means, seed range and counts above noise (+), uncertain (?), below (−). Wall and summed CPU ns/input."
    )

    def section(p):
        return p.arm, tuple(
            (k, p.config[k])
            for k in ("job", "task", "strategy", "variant")
            if k in p.config
        )

    if args.choices:
        if len(args.vary) != 1 or len(set(args.choices)) != len(args.choices):
            raise ValueError("use distinct choices on one comparison axis")
        print(
            "Raw speedups. Per-case selection is optimistic and pays no switching cost."
        )

        def part(p):
            return section(p)[1]

        def subset(p):
            return part(p), tuple((k, p.config[k]) for k in args.by)

        checks = group(independent, part)
        other = group(independent, subset)
        for key, data in sorted(group(pairs, part).items()):
            print(
                f"\n{settings(key)} · {potential(data, args.choices, checks[key], args.floor, across)}"
            )
            if args.by:
                for (_, at), points in sorted(group(data, subset).items()):
                    print(
                        f"  {settings(at)} · {potential(points, args.choices, other[key, at], args.floor, across)}"
                    )
        if not args.metrics:
            return

    counterparts = group(independent, section)
    for (arm, condition), subset in sorted(group(pairs, section).items()):
        print(f"\n{arm} · {settings(condition)}")
        again = counterparts[arm, condition]
        details(subset, args.floor, args.controls, again, across)
        if not args.by:
            diagnostics(subset)
            if across:
                diagnostics(again, "target ")
        if args.by:

            def at_setting(p):
                return tuple((k, p.config[k]) for k in args.by)

            other = group(again, at_setting)
            for key, rs in sorted(group(subset, at_setting).items()):
                result = describe(rs, args.floor, args.controls)
                if independent:
                    prefix = "target" if across else "check"
                    result += (
                        f" · {prefix} {describe(other[key], args.floor, args.controls)}"
                    )
                print(f"  {settings(key)} · {result}")
                diagnostics(rs)
                if across:
                    diagnostics(other[key], "target ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", help="Saved survey under runs/")
    parser.add_argument(
        "filters",
        metavar="KEY=VALUES",
        nargs="*",
        help="Filter the tested arm, e.g. strategy=ikeaht job=read,count",
    )
    parser.add_argument(
        "--vary",
        type=names,
        default=("strategy",),
        help="Comparison axes, e.g. strategy, variant or width,depth",
    )
    parser.add_argument(
        "--base", required=True, help="Reference levels in --vary order"
    )
    parser.add_argument(
        "--by", type=names, default=(), help="Show all matched slices on these axes"
    )
    parser.add_argument(
        "--controls",
        type=names,
        default=(),
        help="Arms known to ignore the varied settings, e.g. boost when varying slice probes",
    )
    parser.add_argument(
        "--floor",
        type=float,
        default=0.05,
        help="Minimum fractional effect for exploratory leads",
    )
    follow = parser.add_mutually_exclusive_group()
    follow.add_argument("--check", help="Held-out --confirm capture of this design")
    follow.add_argument(
        "--transfer", help="Same walks, seeds and traces in a second environment"
    )
    parser.add_argument(
        "--choices",
        type=names,
        default=(),
        help="Estimate the gain from choosing among fixed alternatives, e.g. 64,256",
    )
    parser.add_argument(
        "--metrics",
        type=names,
        default=(),
        help="Inspect numeric diagnostics, e.g. cycles,load_fraction,raw.blocked/boxes",
    )
    parser.add_argument(
        "--output", type=Path, help="Save all matched contrasts as CSV to a new file"
    )
    args = parser.parse_intermixed_args()
    if not 0 <= args.floor < 1:
        parser.error("--floor must be in [0,1)")
    if set(args.vary) & {"seed", "job"}:
        parser.error("jobs and seeds define the comparison")
    compare(args)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        sys.exit(f"decision: {exc}")
