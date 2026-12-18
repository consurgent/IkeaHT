# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Small counterexamples for the research instrument."""

import io
import itertools
import unittest
from contextlib import redirect_stdout

import decision as d
import discover
from observations import counters, index_costs


class Coverage(unittest.TestCase):
    def test_fixed_membership_cannot_cover_a_lookup_level(self):
        def report(*jobs):
            manifest = {
                "design": {"choices": {"job": jobs, "hit": [0, 100]}},
                "complete": 1,
                "samples": 3,
                "walks": [
                    [
                        {"job": j, "seed": 41, "hit": 100 if j == "count" else 0}
                        for j in jobs
                    ]
                ],
            }
            with redirect_stdout(io.StringIO()) as out:
                d.coverage("check", manifest)
            return out.getvalue()

        self.assertNotIn("hit ·", report("growth"))
        self.assertIn("1/2 offered levels unseen [100]", report("read", "count"))


class Counters(unittest.TestCase):
    def test_build_once_with_first_pass(self):
        first = {
            "setup_ns": "80",
            "wall_ns": "20",
            "setup_cpu_ns": "120",
            "cpu_ns": "60",
        }
        rows = [first, dict(first, wall_ns="10", cpu_ns="20")]
        metrics = [
            "first_with_build_ns",
            "phase_with_build_ns",
            "phase_with_build_cpu_ns",
        ]
        self.assertEqual(index_costs(rows, 5), dict(zip(metrics, [20, 11, 20])))
        # Wall times remain valid if the host cannot measure CPU time.
        wall = [{k: v for k, v in r.items() if "_cpu" not in k} for r in rows]
        self.assertEqual(index_costs(wall, 5), dict(zip(metrics[:2], [20, 11])))
        with self.assertRaisesRegex(ValueError, "one index"):
            index_costs([first, dict(first, setup_ns="0")], 5)

    def test_denominators(self):
        names = ("raw.a", "raw.a/n", "instructions")
        rows = [{"a": "1", "n": "1"}, {"a": "2", "n": "10"}, {"a": "0", "n": "1"}]
        # Median of the sample fractions, not the ratio of medians.
        self.assertEqual(dict(counters(rows, names)), {"raw.a": 1, "raw.a/n": 0.2})
        for unknown in [{"n": "0"}, {"n": ""}, {"a": "-1"}, {"n": None}]:
            self.assertIsNone(
                dict(counters([*rows, rows[1] | unknown], names))["raw.a/n"]
            )
        for bad in ["raw.", "raw.a/n/d", "raw.a/"]:
            with self.assertRaisesRegex(ValueError, "raw"):
                dict(counters(rows, [bad]))


class Comparison(unittest.TestCase):
    def setUp(self):
        common = {"job": "read", "seed": 34, "workers": 4}
        self.m = {"walks": [[dict(common, variant=v) for v in ("base", "test")]]}
        self.rows = [
            {
                "walk": 0,
                "cell": i,
                "strategy": s,
                "trace": 124,
                "cpus": "1,2,3,4",
                "ns": t,
                "cpu_ns": 4 * t,
                "mad": 0.01,
                "vs_ctrl": 1.1,
                "mad_ctrl": 0.025,
            }
            for i, s, t in [
                (0, "ctrl", 2),
                (0, "probe", 1),
                (1, "probe", 0.9),
                (1, "ctrl", 1.8),
            ]
        ]

    def match(self, rows):
        return d.match(
            self.m, rows, ("variant",), "base", {"strategy": ("probe",)}, ("ctrl",)
        )

    def test_service_call_is_part_of_a_comparison(self):
        for cell in self.m["walks"][0]:
            cell.update(job="growth", window=1)
        old, _ = self.match(self.rows)
        current = [r | {"build_call": "queued"} for r in self.rows]
        pairs, _ = self.match(current)
        self.assertNotEqual(d.shape(old[0]), d.shape(pairs[0]))
        mixed = [a if a["cell"] == 0 else b for a, b in zip(self.rows, current)]
        matched, excluded = self.match(mixed)
        self.assertFalse(matched)
        self.assertEqual(excluded["different submission calls"], 1)

        # Varying the window deliberately crosses both submission styles.
        self.m["walks"][0][0].update(window=64, variant="test")
        matched, _ = d.match(
            self.m, mixed, ("window",), "64", {"strategy": ("probe",)}, ()
        )
        self.assertEqual(len(matched), 1)

    def test_native_insertion_returns_on_matching_boundaries(self):
        x = self.rows[0] | {"strategy": "ikeaht", "build_call": "queued"}
        y = self.rows[1] | {"strategy": "boost", "build_call": "individual"}
        self.assertTrue(d.same_boundary(y, x))
        self.assertFalse(d.same_boundary(y | {"cell": 1}, x))
        span = x | {"build_call": "span"}
        self.assertFalse(d.same_boundary(span, y))
        self.assertTrue(d.same_boundary(span, y | {"build_call": "loop"}))

    def test_explicit_and_default_arm_order(self):
        x = self.m | {"controls": {"read": ["ctrl", "probe"]}, "samples": 5}
        y = x | {"arms": "ctrl,probe"}
        self.assertTrue(d.same_protocol(x, y))
        for changed in ("probe,ctrl", "ctrl", "ctrl,probe,extra"):
            self.assertFalse(d.same_protocol(x, y | {"arms": changed}))
        read = {"job": "read", "workers": 1}
        x = {"walks": [[read]], "controls": {"read": ["ctrl", "boost_cvisit"]}}
        y = x | {"arms": "ctrl"}
        self.assertTrue(d.same_protocol(x, y))
        self.assertFalse(d.same_protocol(x, y | {"walks": [[read | {"workers": 4}]]}))

    def test_control_and_pairing(self):
        (p,), missing = self.match(self.rows)
        self.assertFalse(missing)
        self.assertAlmostEqual(p.ratio, 1 / 0.9)
        self.assertAlmostEqual(p.ratio / p.movement, 1)
        self.assertAlmostEqual(p.noise, 0.02)
        # Within the cell the paired rotation estimate takes precedence.
        rs, _ = d.match(self.m, self.rows, ("strategy",), "ctrl", {})
        self.assertEqual(len(rs), 2)
        for t in rs:
            self.assertEqual(t.ratio, 1.1)
            self.assertEqual(t.noise, 0.025)
        with self.assertRaisesRegex(ValueError, "control"):
            self.match(self.rows[:-1])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.match(self.rows + self.rows)

    def test_support(self):
        for k, bad in [("trace", 42), ("cpus", "3,2,1,0")]:
            rows = [r | {k: bad} if r["cell"] else r for r in self.rows]
            pairs, excluded = self.match(rows)
            self.assertFalse(pairs)
            self.assertEqual(sum(excluded.values()), 1)
        same = self.match(self.rows)[0]
        check = {"roles": ["confirmation"]}
        with self.assertRaisesRegex(ValueError, "reuses"):
            d.verify(self.m, same, check, same)
        self.m["walks"] = [[r | {"seed": 1485} for r in self.m["walks"][0]]]
        later = self.match(self.rows)[0]
        d.verify({}, same, check, later)
        with self.assertRaisesRegex(ValueError, "support"):
            d.verify({}, same, check, later * 2)
        with self.assertRaisesRegex(ValueError, "executable"):
            d.verify({}, same, check | {"binary": "changed"}, later)
        with self.assertRaisesRegex(ValueError, "--samples from 3 to 5"):
            d.verify({"samples": 3}, same, check | {"samples": 5}, later)
        with self.assertRaisesRegex(ValueError, "confirm"):
            d.verify({}, same, {}, later)

    def test_control_across_an_inert_setting(self):
        self.m["walks"] = [[{"seed": 34, "probes": n} for n in (128, 256)]]

        def contrast(rows, controls=("ctrl",)):
            return d.match(
                self.m, rows, ("probes",), "128", {"strategy": ("probe",)}, controls
            )

        (p,), _ = contrast(self.rows)
        self.assertAlmostEqual(p.ratio / p.movement, 1)
        with self.assertRaisesRegex(ValueError, "control"):
            contrast(self.rows, ("ctrl", "ctrl"))
        with self.assertRaisesRegex(ValueError, "recorded"):
            contrast([r | {"trace": None} for r in self.rows])
        with self.assertRaisesRegex(ValueError, "different work"):
            contrast(
                [r | {"trace": 42} if r["strategy"] == "ctrl" else r for r in self.rows]
            )

    def test_exact_transfer_allows_a_different_host_only_with_matching_work(self):
        x = self.match(self.rows)[0]
        remote = self.m | {"host": {"system": "Darwin"}, "binary": "other"}
        y = self.match([r | {"cpus": "uncontrolled"} for r in self.rows])[0]
        d.verify_transfer(self.m, x, remote, y)
        with self.assertRaisesRegex(ValueError, "support"):
            d.verify(self.m, x, remote, y)
        for edit in [
            {"samples": 7},
            {"arms": ["extra"]},
            {"datasets": {"foo": [{"sha256": "changed"}]}},
        ]:
            with self.assertRaisesRegex(ValueError, "changed"):
                d.verify_transfer(self.m, x, remote | edit, y)
        for edit in [{"trace": 7}, {"trace": None}, {"oracle": 17}]:
            changed = self.match([r | edit for r in self.rows])[0]
            with self.assertRaisesRegex(ValueError, "transfer"):
                d.verify_transfer(self.m, x, remote, changed)
        with self.assertRaisesRegex(ValueError, "same walks"):
            d.verify_transfer(self.m, x, remote, y + y)
        y[0].config["seed"] += 1
        with self.assertRaisesRegex(ValueError, "same walks"):
            d.verify_transfer(self.m, x, remote, y)


class Patterns(unittest.TestCase):
    def test_choice_is_frozen_before_confirmation(self):
        def draws(seed, direction):
            for hit in [0, 100]:
                config = {"seed": seed, "hit": hit}
                r = {"walk": seed, "cell": hit, "cpus": "0"}
                for arm in ("speculate", "defer"):
                    works = (hit == 100) == (arm == "speculate")
                    yield d.Pair(config, arm, r, r, 2 if works == direction else 0.6, 0)

        rows = list(draws(1, True))
        later = list(draws(3, False))
        offered = ("speculate", "defer")
        winners, fixed, held, held_fixed = d.choices(rows, offered, later)
        self.assertEqual(d.speed(winners), 2)
        self.assertEqual(d.speed(held), 0.6)
        self.assertAlmostEqual(d.speed(fixed), d.speed(held_fixed))
        with self.assertRaisesRegex(ValueError, "choice"):
            d.choices(rows[:-1], offered)

        # A transfer holds seeds and choices fixed, even when both
        # target placement and the winner change.
        other = list(draws(1, False))
        for p in other:
            p.x["cpus"] = p.y["cpus"] = "uncontrolled"
        _, _, held, _ = d.choices(rows, offered, other, across=True)
        self.assertAlmostEqual(d.speed(held), 0.6)

    def test_balanced_but_confounded(self):
        cells = [
            {"seed": i, "mode": i % 2, "width": 64 << (i % 2), "hit": m}
            for i, m in itertools.product(range(6), [0, 100])
        ]
        self.assertEqual(
            d.aliases(cells),
            [
                [("mode", 0), ("width", 64)],
                [("mode", 1), ("width", 128)],
            ],
        )
        self.assertFalse(d.aliases(cells + [cells[0] | {"width": 128}]))
        self.assertFalse(d.aliases([]))

    def test_interaction_only(self):
        observations = []
        for seed, x, y in itertools.product(range(4), range(2), range(2)):
            r = {"walk": seed, "cell": x + 2 * y}
            observations.append(
                d.Pair(
                    {"seed": seed, "a": x, "b": y},
                    "test",
                    r,
                    r,
                    1.25 if x == y else 0.8,
                    0.012,
                )
            )
        self.assertAlmostEqual(d.speed(observations), 1)
        results = d.discoveries(observations, 0.05)
        self.assertEqual([len(s) for _, _, s, _ in results], [2] * 4)
        self.assertEqual({s for s, *_ in results}, {1, -1})
        self.assertEqual(len(d.crossings(observations, 0.05)), 4)
        self.assertFalse(d.discoveries(observations[:8], 0.05))
        self.assertFalse(
            d.crossings(
                [p for p in observations if p.config["a"] == p.config["b"]], 0.05
            )
        )
        for p in observations:
            p.noise = 0.2
        self.assertFalse(d.discoveries(observations, 0.05))
        self.assertFalse(d.crossings(observations, 0.05))

    def test_variants(self):
        def rows(i):
            return [
                {
                    "variant": name,
                    "ns": cost,
                    "mad": 0.01,
                    "strategy": "get",
                    "trace": i,
                }
                for name, cost in zip(["A", "B"], [1, 1.09] if i < 9 else [1.09, 1])
            ]

        l = discover.summarize(rows(0), ["variant"])
        r = discover.summarize(rows(1), ["variant"])
        self.assertFalse(discover.signal(l, r)[1])
        s = discover.summarize(rows(9), ["variant"])
        self.assertTrue(discover.signal(l, s)[1])
        contrasts = []
        for i in (0, 1):
            batch = rows(i) + [
                {
                    "variant": "C",
                    "ns": 2 if i else 0.5,
                    "mad": 0.01,
                    "strategy": "get",
                    "trace": i,
                }
            ]
            contrasts.append(
                discover.summarize(batch, ["variant"], contrast=["A", "B"])
            )
        self.assertEqual(discover.signal(*contrasts), (0, False))
        with self.assertRaisesRegex(ValueError, "missing"):
            discover.summarize(rows(0), ["variant"], contrast=["A", "C"])
        with self.assertRaisesRegex(ValueError, "inputs"):
            discover.summarize([rows(0)[0], rows(2)[1]], ["variant"])
        for goal in ("change", "balanced", "speed"):
            search = discover.Search(17, 7, goal)
            for _ in range(search.limit):
                idx, _ = search.choose()
                search.observe(idx, discover.summarize(rows(idx), ["variant"]))
            if goal == "change":
                self.assertTrue({8, 9} <= search.data.keys())
