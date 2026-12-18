# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Design and inference tests that need no installed benchmark dependencies."""

import copy
import io
import json
import random
import shlex
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import compare
import discover
import evaluate
import machine
import observations
import survey
import walks


class Sampling(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name)

    def plan(self, *args, seed=51):
        with patch("sys.argv", ["survey", "test", *args]):
            a = survey.parse()
        return walks.plan(a, seed, lambda name: self.root / name)

    def save(self, name, plan, samples=5):
        spec, groups, _ = plan
        p = self.root / name
        p.mkdir()
        (p / "manifest.json").write_text(
            json.dumps(
                {
                    "design": spec,
                    "walks": groups,
                    "complete": len(groups),
                    "samples": samples,
                    "arms": None,
                    "controls": walks.CONTROLS,
                }
            )
        )

    def test_performance_guide(self):
        # Inspect the actual copyable commands without a build or network.
        with (
            patch.object(evaluate, "INPUT", self.root / "separate folder"),
            patch.object(survey, "RUNS", self.root),
        ):
            for name in evaluate.RECIPES:
                with (
                    self.subTest(name=name),
                    patch("sys.stdout", new_callable=io.StringIO) as log,
                    patch("sys.argv", ["evaluate", name, "--tag", "demo", "--show"]),
                ):
                    evaluate.main()
                    draws = [
                        cmd[2:]
                        for cmd in map(shlex.split, log.getvalue().splitlines())
                        if cmd[1:2] == ["tools/survey.py"]
                    ]
                    expected = {"quick": 1, "adaptive": 3}.get(name, 2)
                    self.assertEqual(len(draws), expected)
                    spec, walks_, _ = self.plan(
                        *draws[0][1:], seed=evaluate.RECIPES[name].seed
                    )
                    self.assertEqual(len(walks_), 2 if name == "quick" else 5)
                    axes = evaluate.RECIPES[name].split.split(",")
                    if name == "adaptive":
                        axes.append("hit")
                    self.assertEqual(spec["cross"], axes)
                    if name != "quick":
                        self.assertIn("--confirm", draws[-1])
                    if name == "adaptive":
                        self.assertIn("--fresh", draws[1])
                    self.assertFalse(any(self.root.iterdir()))

    def test_setup_order_balances_walks_and_survives_replay(self):
        _, groups, _ = self.plan(
            "job=join", "workers=8", "select=5,95", "--cross", "select", "--walks", "5"
        )
        base = {"arms": None, "controls": walks.CONTROLS, "walks": groups}
        m = base | {"starts": survey.starts(groups, 7919, {})}
        first = [survey.participants(m, g[0])[0] for g in groups]
        self.assertCountEqual(first, walks.CONTROLS["join"])
        # A retained walk can move when a time budget admits fresh work first.
        replay = m | {"starts": survey.starts(groups[::-1], 395, m)}
        for g in groups:
            self.assertEqual(
                survey.participants(replay, g[1]), survey.participants(m, g[0])
            )
        for earlier in [base, base | {"starts": survey.starts(groups, 7919, base)}]:
            self.assertEqual(
                survey.participants(earlier, groups[0][0]), walks.CONTROLS["join"]
            )

    def test_recipe_inputs_and_collisions(self):
        with (
            patch.object(evaluate, "INPUT", self.root),
            patch.object(survey, "RUNS", self.root),
        ):
            preview = evaluate.prepare("amounts", None, True)
            self.assertEqual(evaluate.prepare("amounts", None), preview)
            self.assertEqual(
                survey.digest(self.root / "customers.u64"),
                "4e143f740aace9da68f29f01e3b8ceb87594f360f06ec6c981abd766526ea51d",
            )
            self.assertEqual(
                survey.digest(self.root / "amounts.u64"),
                "437b3b7f023a3823b08feda02495331e9e317faf25c64f83a6277acc0c74c815",
            )
            with self.assertRaisesRegex(ValueError, "--books"):
                evaluate.prepare("prose", self.root)
            (self.root / "pg100.body").write_bytes(b"not the recorded input")
            with self.assertRaisesRegex(ValueError, "edition"):
                evaluate.prepare("prose", self.root)
            (self.root / "demo-build-check").mkdir()
            with (
                patch("sys.argv", ["evaluate", "group", "build", "--tag", "demo"]),
                patch("subprocess.run") as launch,
            ):
                with self.assertRaisesRegex(ValueError, "demo-build-check"):
                    evaluate.main()
                launch.assert_not_called()

    def test_fail_before_execution(self):
        for arg in (
            "--timeout=nan",
            "--seconds=inf",
            "--cpus=1,1",
            "--cpus=-1",
            "--cpus=",
            "--focus=boost",
        ):
            with (
                self.subTest(arg=arg),
                patch("sys.stderr"),
                self.assertRaises(SystemExit),
            ):
                self.plan("--plan", arg)
        for arg in ("width=128,512", "depth=1", "probes=0"):
            with self.subTest(arg=arg), self.assertRaises(ValueError):
                self.plan("job=build", "--plan", arg)

    def test_native_controls(self):
        def choices(job, workers, window):
            c = {"job": job, "workers": workers, "window": window}
            return walks.arms(c, None, walks.CONTROLS)

        for workers in (1, 8):
            for window in (1, 2, 16, 2039):
                counts = choices("count", workers, window)
                self.assertEqual("boost_scalar" in counts, window > 1 and workers > 1)
                build = choices("build", workers, window)
                self.assertEqual(build, ["ikeaht", "boost"])
                for job in ("count", "read", "build", "group"):
                    self.assertIn("boost", choices(job, workers, window))
                for job in ("read", "join", "bfs", "text"):
                    names = choices(job, workers, window)
                    self.assertEqual("boost_cvisit" in names, workers > 1)
                    self.assertEqual(
                        "boost_move" in names, workers > 1 and job != "read"
                    )

    def test_explicit_worker_counts(self):
        for job in ("read", "build", "count", "join", "group", "text", "bfs"):
            _, walks_, _ = self.plan(f"job={job}", "workers=1,3,6,8,12")
            for walk in walks_:
                self.assertEqual({c["workers"] for c in walk}, {1, 3, 6, 8, 12})
        with self.assertRaisesRegex(ValueError, "workers"):
            self.plan("workers=1,0")

    def test_replay_preserves_paired_rotations(self):
        def samples(*args):
            with patch("sys.argv", ["survey", "test", *args]):
                a = survey.parse()
            walks.plan(a, 51, lambda name: self.root / name)
            return a.samples

        self.save("a", self.plan("job=read"), samples=3)
        self.assertEqual(samples("job=read"), 5)
        self.assertEqual(samples("--replay", "a"), 3)
        self.assertEqual(samples("--replay", "a", "--confirm"), 3)
        self.assertEqual(samples("--replay", "a", "--samples", "5"), 5)
        self.save("broken", self.plan("job=read"), samples=0)
        with self.assertRaisesRegex(ValueError, "--samples"):
            samples("--replay", "broken")

    def test_control_change_requires_a_choice_on_replay(self):
        self.save("a", self.plan("job=count"))
        path = self.root / "a" / "manifest.json"
        m = json.loads(path.read_text())
        m["controls"]["count"] = ["ikeaht"]
        path.write_text(json.dumps(m))
        with self.assertRaisesRegex(ValueError, "defaults changed"):
            self.plan("--replay", "a")
        self.plan("--replay", "a", "--arms", "ikeaht,boost")

    def test_returning_input(self):
        names = ["orders", "actors"]
        for name in names:
            (self.root / name).write_text(name)

        def sample(prior, selected, given=()):
            data = [f"{n}={self.root / n}" for n in given]
            cells = [[{"job": "group", "dataset": selected}]]
            used, idle = survey.datasets(data, cells, prior)
            self.assertEqual(list(used), [selected])
            return {"datasets": used, "idle_inputs": idle}

        first = sample({}, "orders", names)
        self.assertNotIn("sha256", first["idle_inputs"]["actors"][0])
        second = sample(first, "actors")
        self.assertEqual(second["idle_inputs"], first["datasets"])
        (self.root / "actors").write_text("changed")
        third = sample(second, "orders")
        self.assertEqual(third["datasets"], first["datasets"])
        with self.assertRaisesRegex(ValueError, "actors has changed"):
            sample(third, "actors")
        (self.root / "moved").write_text("actors")
        actual, _ = survey.datasets(
            [f"actors={self.root / 'moved'}"],
            [[{"job": "group", "dataset": "actors"}]],
            third,
        )
        self.assertEqual(actual["actors"][0]["path"], str(self.root / "moved"))

    def test_current_drivers(self):
        root = survey.ROOT / "build" / "benchmark"
        for job, explicit in [
            ("slice", "slice"),
            ("read", "ownership"),
            ("join", "applications"),
            ("growth", "service"),
        ]:
            self.assertEqual(survey.driver(job, None), root / explicit)
            self.assertEqual(survey.driver(job, self.root), self.root / explicit)
            path = self.root / "other-executable"
            self.assertEqual(survey.driver(job, path), path)
        self.assertIn("ikeaht", walks.CONTROLS["slice"])
        self.assertEqual(walks.CONTROLS["resize"], ["keep", "rebuild"])
        with patch("sys.argv", ["survey", "trial", "--binary", str(self.root)]):
            args = survey.parse()
        with self.assertRaisesRegex(ValueError, "growth needs executable .*service"):
            survey.drivers(args, [[{"job": "growth"}]])

    def test_default_handoffs(self):
        for job in ("resize", "freeze"):
            _, groups, _ = self.plan(f"job={job}", "--cross", "workers,entries")
            for group in groups:
                for cell in group:
                    if job == "resize":
                        self.assertNotEqual(cell["workers"], cell["origin"])
                    # The default reservation must support resize_first too.
                    self.assertGreaterEqual(
                        cell["entries"], cell["workers"] * 1024 * 26
                    )

    def test_hits_fixed_by_the_operator(self):
        for job in ("count", "build", "growth", "resize", "freeze"):
            with self.assertRaisesRegex(ValueError, "cannot vary hit"):
                self.plan("job=" + job, "--follow", "hit")
        with self.assertRaisesRegex(ValueError, "cannot vary hit"):
            self.plan("job=slice", "task=increment", "--follow", "hit")
        self.plan("job=slice", "task=read,assign", "--cross", "task", "--follow", "hit")

    def test_follow_checks_realized_controls_before_execution(self):
        axes = ("job=slice", "task=increment,read", "hit=0,50,100", "--follow", "hit")
        with self.assertRaisesRegex(ValueError, "same controls.*task=increment"):
            self.plan(*axes, "--cross", "task", "--plan")
        with self.assertRaisesRegex(ValueError, "two distinct levels"):
            self.plan(*axes, "--walks", "4", "--balance")
        counts = ("job=count", "workers=1,2", "window=256", "--follow", "workers")
        with self.assertRaisesRegex(ValueError, "same controls.*boost_scalar"):
            self.plan(*counts)
        self.plan(*counts, "--focus", "ikeaht")

    def test_paired(self):
        args = [
            "job=read,count",
            "workers=1,2",
            "hit=0,100",
            "--cross",
            "workers,job,hit",
            "--walks",
            "5",
        ]
        design = self.plan(*args)
        self.assertEqual(self.plan(*args), design)
        for group in design[1]:
            self.assertEqual(len(group), 6)
            self.assertEqual(len({c["seed"] for c in group}), 1)
            self.assertEqual(len({c["domain"] for c in group}), 1)
        self.save("a", design)
        replay = self.plan("--replay", "a")
        self.assertEqual(replay[2].count("fresh"), 1)
        old = {group[0]["seed"] for group in design[1]}
        for source, group, role in zip(design[1], replay[1], replay[2], strict=True):
            if role == "fresh":
                self.assertNotIn(group[0]["seed"], old)
            else:
                self.assertEqual(group, source)
        self.save("b", replay)
        check = self.plan("--replay", "b", "--confirm")
        for old_group, new_group in zip(replay[1], check[1], strict=True):
            self.assertNotEqual(old_group[0]["seed"], new_group[0]["seed"])
            self.assertEqual(
                old_group, [c | {"seed": old_group[0]["seed"]} for c in new_group]
            )

    def test_balanced_walks(self):
        opts = [
            "job=read",
            "domain=dense,spaced,wide",
            "order=linear,shuffle",
            "--walks",
            "12",
            "--balance",
            "--cross",
            "workers",
        ]
        first = self.plan(*opts)
        self.assertEqual(self.plan(*opts), first)
        self.save("balanced", first)
        replay = self.plan("--replay", "balanced", "--fresh", "0.5")
        for _, groups, roles in (first, replay):
            for name, count in (("domain", 3), ("order", 2)):
                levels = [g[0][name] for g, r in zip(groups, roles) if r != "retained"]
                for i in range(0, len(levels), count):
                    self.assertEqual(len(set(levels[i : i + count])), count)

    def test_join_submission(self):
        opts = ["job=join", "workers=1", "--walks", "1"]
        _, [default], _ = self.plan(*opts)
        self.assertNotIn("submission", default[0])
        submissions = ["queued", "buffered", "prepared", "window"]
        plan = self.plan(
            *opts, "submission=" + ",".join(submissions), "--cross", "submission"
        )
        self.save("callers", plan)
        _, [cells], _ = plan
        self.assertCountEqual([c["submission"] for c in cells], submissions)
        self.assertEqual(len({c["seed"] for c in cells}), 1)
        _, [same], _ = self.plan("--replay", "callers", "--fresh", "0")
        self.assertEqual(cells, same)

    def test_operator_slice(self):
        args = [
            "job=slice",
            "task=read,increment,assign,mixed",
            "burst=3,7",
            "start=reserved,primed",
            "hit=50",
            "--walks",
            "2",
            "--cross",
            "task,start,burst",
        ]
        spec, groups, _ = self.plan(*args)
        self.assertEqual(len(groups[0]), 6)
        for g in groups:
            for c in g:
                self.assertEqual(c["workers"], 1)
                self.assertNotIn("depth", c)
                if c["task"] != "assign":
                    self.assertEqual(c["start"], "primed")
                if c["task"] in ("increment", "assign"):
                    self.assertEqual(c["requests"], c["entries"])
        cases = self.root / "cases.json"
        cases.write_text(json.dumps(groups))
        self.assertEqual(self.plan("--exact", str(cases))[1], groups)
        self.save("x", (spec, groups, []))
        self.assertEqual(self.plan("--replay", "x", "--fresh", "0")[1], groups)

    def test_unknown_replay_axes(self):
        for where in ("choices", "cell"):
            spec, groups, roles = self.plan("job=read", "--walks", "4")
            if where == "choices":
                spec["choices"]["unexpected"] = [5]
            else:
                groups[0][0]["unexpected"] = 5
            self.save(where, (spec, groups, roles))
            with self.assertRaisesRegex(
                ValueError, "unrecognized replay axes.*unexpected"
            ):
                self.plan("--replay", where)

    def test_defaults(self):
        self.assertEqual(walks.CONTROLS["slice"], ["ikeaht", "boost"])
        self.assertEqual(walks.CONTROLS["count"], ["ikeaht", "boost", "boost_scalar"])
        self.assertEqual(
            walks.CONTROLS["bfs"],
            ["ikeaht", "frozen", "boost", "boost_cvisit", "boost_move"],
        )
        for job in walks.CONTROLS:
            args = ["job=" + job, "workers=1" if job == "slice" else "workers=2"]
            spec, groups, roles = self.plan(*args)
            self.save(job, (spec, groups, roles))
            self.assertEqual(self.plan("--replay", job, "--fresh", "0")[1], groups)

    def test_native_participants_need_compatible_work(self):
        self.plan("job=slice", "--arms", "ikeaht,boost," + ",".join(walks.PEERS))
        self.assertEqual(survey.driver("slice", self.root, True), self.root / "peers")
        for arm in walks.PEERS:
            with self.assertRaisesRegex(ValueError, arm + " unavailable"):
                self.plan("job=build", "workers=2", "--arms", "ikeaht," + arm)
        for job in ("join", "text", "bfs", "read"):
            with self.assertRaisesRegex(ValueError, "boost_cvisit unavailable"):
                self.plan("job=" + job, "workers=1", "--arms", "ikeaht,boost_cvisit")
        for job in ("join", "text", "bfs"):
            self.plan(
                "job=" + job, "workers=2", "--arms", "frozen,boost_move,boost_cvisit"
            )
        with self.assertRaisesRegex(ValueError, "boost_move unavailable"):
            self.plan("job=count", "workers=2", "--arms", "ikeaht,boost_move")

    def test_named_participants(self):
        names = ["--build", "prior=A", "--build", "current=B"]
        draw = self.plan("job=read", "--walks", "2", *names)
        self.save("named", draw)
        replay = ["--replay", "named", "--fresh", "0"]
        self.assertEqual(self.plan(*replay, "--plan")[1], draw[1])
        self.assertEqual(self.plan(*replay, *names)[1], draw[1])
        for builds in ([], names[:2], [*names, "--build", "extra=C", "--plan"]):
            with self.assertRaisesRegex(ValueError, "matching --build"):
                self.plan(*replay, *builds)

    def test_confirm_retains_cross_walk_placement(self):
        groups = self.plan("job=read", "workers=1", "--walks", "2")[1]
        extra = [[dict(g[0], hit=17) for g in groups]]
        originals = groups + extra
        path = self.root / "shared.json"
        path.write_text(json.dumps(originals))
        self.save("shared", self.plan("--exact", str(path)))
        _, refreshed, _ = self.plan("--replay", "shared", "--confirm")
        before = {g[0]["seed"] for g in groups}
        after = [g[0]["seed"] for g in refreshed[:2]]
        self.assertEqual(len(set(after)), 2)
        self.assertTrue(before.isdisjoint(after))
        self.assertEqual([c["seed"] for c in refreshed[2]], after)

    def test_exact_application_replay(self):
        groups = self.plan("job=bfs", "--walks", "3", "labels=mixed", "root=sample")[1]
        path = self.root / "cases.json"
        path.write_text(json.dumps(groups))
        panel = self.plan("--exact", str(path))
        self.assertEqual(panel[1], groups)
        self.save("a", panel)
        redrawn = self.plan("--replay", "a", "--fresh", "1")
        self.assertTrue(
            all(
                c["job"] == "bfs" and c["labels"] == "mixed"
                for g in redrawn[1]
                for c in g
            )
        )
        path.write_text(json.dumps([{"job": "bfs", "seed": 10}]))
        with self.assertRaises(ValueError):
            self.plan("--exact", str(path))

    def test_support(self):
        self.assertEqual(walks.levels("workers", "1..8*2,3"), [1, 2, 4, 8, 3])
        self.assertEqual(walks.levels("hit", "5..15+5"), [5, 10, 15])
        for bad in ["0..9*2", "10..9+1", "20..500*1", "1..2+0"]:
            with self.assertRaises(ValueError):
                walks.levels("workers", bad)
        _, g, _ = self.plan(
            "job=resize", "--cross", "workers,origin", "origin=1,3", "workers=1,3"
        )
        self.assertEqual({(c["workers"], c["origin"]) for c in g[0]}, {(3, 1), (1, 3)})
        _, g, _ = self.plan(
            "job=read", "workers=1", "--build", "a=file1", "--build", "b=file2"
        )
        for group in g:
            self.assertEqual(len(group), 2)
            self.assertEqual(
                group[0] | {"variant": "same"}, group[1] | {"variant": "same"}
            )

    def test_uncontrolled_placement(self):
        cpu = {"placement": "uncontrolled", "l2_choices": [4096, 2048]}
        cell = {"job": "slice", "workers": 1, "pmu": 0}
        self.assertEqual(machine.choose(cpu, cell, None), [])
        self.assertEqual(machine.coordinate(cpu, []), {"cpus": "uncontrolled"})
        for job in ("read", "build", "count", "join", "bfs", "text", "group"):
            self.assertEqual(
                machine.choose(cpu, cell | {"job": job, "workers": 8}, None), []
            )
        for extra in [
            {"placement": "compact"},
            {"pmu": 1},
            {"workers": 2},
            {"job": "growth"},
            {"job": "freeze"},
            {"job": "resize"},
        ]:
            with self.assertRaises(ValueError):
                machine.choose(cpu, cell | extra, None)
        with self.assertRaises(ValueError):
            machine.choose(cpu, cell, [0])
        for pins in (None, [0]):
            with self.assertRaises(ValueError):
                machine.coordinate(cpu, pins)

    def test_topology(self):
        cpus = {}
        for i in range(8):
            core = i % 4
            cpus[i] = {
                "node": core // 2,
                "socket": 0,
                "core": core,
                "cache": {"3": {"cpus": core // 2, "bytes": 4096}},
            }
        topology = {"cpus": cpus}
        for name, expected in [
            ("siblings", [0, 4]),
            ("compact", [0, 1]),
            ("spread", [0, 2]),
        ]:
            pins = machine.choose(
                topology, {"job": "read", "workers": 2, "placement": name}, None
            )
            self.assertEqual(pins, expected)
            coordinate = machine.coordinate(topology, pins)
            self.assertEqual(coordinate["l3_bytes"], 8192 if name == "spread" else 4096)
            self.assertEqual(coordinate["cores"], 1 if name == "siblings" else 2)
        with self.assertRaises(ValueError):
            machine.choose(
                topology, {"job": "resize", "workers": 2, "origin": 3}, [0, 1]
            )


class Discovery(unittest.TestCase):
    def search(self, curve, count, goal="change", reverse=False):
        selected = {}
        search = discover.Search(len(curve), count, goal, reverse)
        for _ in range(search.limit):
            i, why = search.choose()
            self.assertNotIn(i, selected)
            selected[i] = why
            search.observe(i, discover.summarize(curve[i], []))
        self.assertIn(0, selected)
        self.assertIn(len(curve) - 1, selected)
        return selected

    def test_knows_costs_not_labels(self):
        # A and B exchange places. Both remain comfortably ahead of C.
        curve = []
        for i in range(33):
            a, b = (1.1, 1) if i < 17 else (1, 1.1)
            curve.append(
                [
                    {
                        "strategy": "a",
                        "ns": a,
                        "vs_b": b / a,
                        "vs_c": 3 / a,
                        "mad": 0.01,
                    },
                    {
                        "strategy": "b",
                        "ns": b,
                        "vs_a": a / b,
                        "vs_c": 3 / b,
                        "mad": 0.01,
                    },
                ]
            )
        for reverse in (False, True):
            visits = self.search(curve, 8, reverse=reverse)
            self.assertTrue({16, 17} <= visits.keys())
            self.assertIn("crossover", visits.values())
        noisy = copy.deepcopy(curve)
        for rows in noisy:
            for r in rows:
                r["mad"] = 0.12
        self.assertNotIn("crossover", self.search(noisy, 8).values())

    def test_coverage_and_precision(self):
        rng = random.Random(137)
        flat = [
            [{"strategy": "a", "ns": 1 + rng.random() * 0.01, "mad": 0.01}]
            for _ in range(33)
        ]
        selected = self.search(flat, 8)
        self.assertEqual(selected[1], "gallop")
        self.assertEqual(selected[3], "gallop")
        for goal in ("even", "change", "speed"):
            self.assertEqual(set(self.search(flat, 34, goal)), set(range(33)))
        for knee in range(1, 32):
            curve = copy.deepcopy(flat)
            for i in range(knee, 33):
                curve[i][0]["ns"] += 0.5
            self.assertTrue({knee - 1, knee} <= self.search(curve, 7).keys())

    def test_companions(self):
        spec = {
            "search": {"axis": "hit", "points": 5, "goal": "change", "focus": None},
            "cross": ["hit", "workers"],
        }
        cells = [{"workers": w, "seed": 16, "hit": h} for w in [1, 8] for h in range(9)]
        visited = []

        def execute(c):
            visited.append(c)
            return [
                dict(
                    c,
                    strategy="a",
                    ns=1 if c["workers"] == 1 or c["hit"] < 5 else 2,
                    mad=0.01,
                )
            ]

        result = discover.follow(cells, spec, execute)
        self.assertEqual(len(result["selected"]), 5)
        self.assertTrue(
            {(w, h) for w in (1, 8) for h in (4, 5)}
            <= {(c["workers"], c["hit"]) for c in visited}
        )
        with self.assertRaises(ValueError):
            discover.follow(cells[1:], spec, execute)


class Service(unittest.TestCase):
    def test_per_sample_denominators_and_exposures(self):
        fields = {
            phase + "_" + key: 0
            for phase in ("submit", "progress", "maintenance")
            for key in ("calls", "max_ns", "over100", "over200")
        }
        fields.update(initial_bytes=0, change_ns=0, initial_rss=100, baseline_rss=100)
        small = fields | {"peak_rss": 220, "final_rss": 220, "storage_bytes": 60}
        large = fields | {"peak_rss": 460, "final_rss": 400, "storage_bytes": 300}
        summary = observations.service_summary([small, large])
        self.assertAlmostEqual(summary["peak_factor"], 1.1)
        self.assertEqual(summary["max_peak_factor"], 1.2)
        self.assertEqual(summary["peak_to_storage"], 1.6)
        self.assertEqual(summary["max_peak_to_storage"], 2)
        self.assertNotIn("close_calls", summary)

        # A final snapshot can postdate the recorded high-water mark.
        late = observations.service_summary([small | {"final_rss": 224}])
        self.assertEqual(late["peak_rss"], 224)
        self.assertEqual(late["peak_factor"], 1)

        one = {
            "close_calls": 4,
            "close_max_ns": 210000,
            "close_over100": 1,
            "close_over200": 1,
        }
        two = {
            "close_calls": 4,
            "close_max_ns": 1000,
            "close_over100": 0,
            "close_over200": 0,
        }
        sample = observations.service_summary([small | one, large | two])
        self.assertEqual(sample["close_calls"], 8)
        self.assertEqual(sample["close_max_ns"], 210000)
        self.assertEqual(sample["close_over200"], 1)
        del small["storage_bytes"]
        incomplete = observations.service_summary([small, large])
        self.assertNotIn("peak_to_storage", incomplete)


class ReplayComparison(unittest.TestCase):
    def setUp(self):
        self.m = {"walks": [[{"job": "read", "workers": 1, "seed": 12}]]}
        self.data = [
            {
                "ns": n,
                "strategy": k,
                "cpu_ns": n,
                "walk": 0,
                "cell": 0,
                "mad": 0.01,
                "trace": 91,
                "cpus": "0",
            }
            for k, n in (("x", 1), ("b", 1.3), ("c", 1.6))
        ]

    def test_require_exact_input_affinity_and_unambiguous_matches(self):
        for changed in (
            [row | {"trace": 90} for row in self.data],
            [row | {"boost_api": "concurrent.bulk_visit"} for row in self.data],
            [row | {"build_call": "queued"} for row in self.data],
            [row | {"cpus": "2"} for row in self.data],
        ):
            self.assertFalse(
                compare.contrast(self.m, changed, self.m, self.data, "ref")
            )
        self.assertFalse(
            compare.contrast(self.m, self.data, self.m, self.data * 2, "ref")
        )
        self.assertEqual(
            len(compare.contrast(self.m, self.data, self.m, self.data, "ref")), 3
        )

    def test_priority_and_replication(self):
        equal = compare.contrast(self.m, self.data, self.m, self.data, "ref")
        self.assertFalse(compare.followup(self.m, equal))
        current = [
            r | {"ns": r["ns"] * (1.3 if r["strategy"] == "x" else 1)}
            for r in self.data
        ]
        changes = compare.contrast(self.m, current, self.m, self.data, "ref")
        top = compare.prioritize(changes)[0]
        self.assertEqual(top["strategy"], "x")
        self.assertIn("relative", top["flags"])
        self.assertEqual(compare.followup(self.m, changes), self.m["walks"])
        common = [r | {"ns": r["ns"] * 1.3} for r in self.data]
        drift = compare.contrast(self.m, common, self.m, self.data, "ref")
        self.assertTrue(all(x["priority"] < top["priority"] for x in drift))
        self.assertTrue(all("ns" in x["flags"] for x in drift))
