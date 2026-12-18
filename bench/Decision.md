# Read a comparison

Start with the [survey](README.md) to create a capture. Use the
decision reader to challenge a choice inside the recorded design.
It verifies the raw summary inputs again, including rotations,
coordinates and checksums. It never uses elapsed rows from an
unfinished walk.

```sh
python3 tools/survey.py widths job=read workers=1,2 probes=64,128,256 \
  --cross workers,probes --arms ikeaht,frozen,boost --walks 5 --samples 6 \
  width=256 window=1024 entries=86771,925399 requests=405373 --balance --seed 571240
python3 tools/decision.py widths --base boost --by workers
python3 tools/decision.py widths strategy=ikeaht --vary probes --base 128
python3 tools/survey.py check-widths --replay widths --confirm --samples 6 --seed 881007
python3 tools/decision.py widths strategy=ikeaht --vary probes --base 128 \
  --check check-widths --output matched.csv
```

The first comparison is between arms of a caller, the next between
probe widths for one arm. The final one checks the discovery results
with new seeds. A held-out draw can refute a claim. Use a further
draw if it changes the choice of settings under consideration.

For joins, text and BFS, use
`--metrics first_with_build_ns,phase_with_build_ns,phase_with_build_cpu_ns`
to include the index once. Each metric is per original input. The first
includes the initial pass only. The other two include that pass and
every rotation. The CPU metric combines process CPU during construction
and worker CPU during execution where both were recorded. These
columns appear in `summary.csv` alongside the steady rates. A speedup
in the decision report always refers to the steady wall time.

A width of 256 can only help if work reaches it. This example allows
256 requests per box and sends windows of 1,024. To test a fixed
transport budget, cross both `width` and `depth`, then use
`--vary width,depth --base 128,4`. To compare two physical builds use
`--build left=DIR1 --build right=DIR2` in the survey and
`--vary variant --base left --controls boost` here. Filter to
`strategy=ikeaht` when using Boost to check for control movement.

Use the original executable for an exact replay. A new compilation
requires a new draw or a declared comparison. Pair only identical
work. The decision reader joins on all remaining coordinates inside
each walk, including placement seed. It refuses to pair different
trace identities or unrequested affinity changes and reports missing
support. A missing trace on both sides leaves only the harness's
coordinate and correctness checks. Keep that weaker result separate
from trace-verified evidence. Only change implementation or scheduling
choices on the comparison axis. Use other settings as filters or
grouping axes.

## What the numbers say

* **Above one favors the alternative.** This is the speedup convention.
  Historical `changes.csv` tracks increased *cost* in the other direction.
  In one file use the median of paired wall time ratios. Between cells
  or linked variants compare cell medians. Equal sample indices in
  separate processes do not make a paired timing observation.
* Geometric means give each matched contrast one vote. Show distinct
  placement seeds and the range of their geometric means alongside.
  The range describes observed heterogeneity. It is not a confidence
  interval. Repeated rotations, adjacent visits and many cells sharing
  an input remain dependent.
* The + and − counts require the absolute log speedup to exceed both
  log(1 + floor) and twice log(1 + dispersion). The default floor is
  5%. Use the paired relative MAD where available within a cell or the
  sum of the two relative MADs across cells. Other pairs count as
  uncertain. This descriptive screen can miss bimodal timings. The
  start-spread warning shows how much the result changes when omitting
  pairs with a worker starting at least 10% of wall time after the
  first in any measured rotation. The headline includes them.
* Wall and total thread CPU are ns per original input. Where boxes
  exist on both sides, waits/box is the median across cells of the
  ratio of median wait and box counts. It measures encounters with
  insufficient credit. A single encounter could wait indefinitely.
* Named controls must run in both processes and be unchanged in intent.
  Their joint speedup is a geometric mean. Dividing by it tests
  sensitivity to common movement. A compiler or layout change can
  affect a control differently. Inspect its raw movement too. For a
  setting other than a physical variant the report requires matching
  traces and placement as well. The caller must establish that the
  controls ignore the setting. The report flags the largest drift
  above the effect floor, even when pooled drift is small.
* The reader screens single conditions and intersections on axes with
  up to twelve observed levels. A proposed region needs at least three
  supporting seeds, at least three quarters of its seeds beyond the
  floor in the same direction, and half its contrasts clear of noise.
  Its effect must differ from each immediate parent by the floor in
  log space. Rank by absolute log speedup times square root of the
  number of contrasts. Display both gains and losses. These are leads
  selected after looking at the data. A switch is a bracket between
  visited endpoints in the same walk and fixed context, with opposite
  signs outside the screen. Unvisited levels remain unknown.
* `--check` requires the same hardware, executable, data hashes,
  rotation count and matched support per seed as the named parent,
  with new placement seeds. Report the same questions on that sample.
  The reader does not search the check for additional regions. Test
  generalization to different dimensions and machines separately.

Use `--output` to save all matched pairs, their raw costs, coordinates,
digests where recorded and attached diagnostics. Use the reported walk
and cell indices for the original raw CSV and exact settings in the
manifest. Examine start times, per-worker CPU, effective hit rate,
memory and unfinished work before attributing a difference to the library.

## Will the decision travel?

Use the **same inputs** across environments and keep controls local to
each one. In the example above, Boost ignores IkeaHT’s probe width.
Build a second executable with a different compiler in
`build/other`. Compare the difference between widths on both links.

```sh
make -j4 CXX=g++ BUILD=build/other benchmark
python3 tools/survey.py other --replay widths --fresh 0 --samples 6 --binary build/other/benchmark
python3 tools/decision.py widths strategy=ikeaht --vary probes --base 128 \
  --controls boost --by workers --transfer other
```

`--transfer` compares the matched walks including seeds, data digests,
sample counts, arm order, ordered input digests and recorded answer digests.
Explicit `--arms` may match the default when they select exactly the
same rotation in every cell.
It rejects changed support and missing traces. The executable, host
and CPU order may differ. The target column gives **another local
comparison** with the corresponding base. A decision trained in the
first capture can cost more on the target than its own best fixed
alternative. Use `--output` to retain both sets of rows by capture.
Use `--check` separately to test the choice on fresh seeds.

To move a study, save the completed walks from the manifest as an
exact JSON list. Use `--exact` with the same samples and participants
on each machine. Disable PMU on **both** if one lacks counters. Keep
each capture directory intact when bringing results back. Explicitly
record compiler, target, link flags and topology with the evidence.
Changing position, binary and hardware together cannot isolate the
instruction set or the processor.

Use `--metrics ctrl_bytes,storage_bytes,ctrl_l2,storage_l2,ctrl_l3,storage_l3`
where measured. Ratios divide by the **sum of distinct exposed caches**
of that level on the selected CPUs. This is a capacity comparison.
A shared array need not partition evenly or be resident. Unpinned
Darwin runs report possible L2 sizes and omit ratios. CPU time sums
participating threads. The fault and preemption counts available for
the single-worker slice cover its process. The scheduler chooses core types.

## Check the design as well as the timing

`--balance` in the survey shuffles a round of each nuisance axis
across the proposed walks before repeating. The completed walks can
still miss levels due to the budget, validity rules or an axis that
doesn't apply. The report lists unvisited levels and up to four sets
of levels seen on at least two seeds that always occurred together.
This check covers low-cardinality settings shared by the walks in the
capture. It cannot certify independent variation. Cross the relevant
axes explicitly to attribute an effect. For example, use
`--cross hit,pattern` to compare order at the same membership rate.

With two or more named physical builds, use
`--follow hit --focus ikeaht --contrast left,right` in survey.py
to drive the search with the speed ratio between those builds.
Keep controls in the experiment. Without `--contrast`, changes
in other ratios or absolute costs can attract probes too. Neither
adaptive design represents a population of application queries.
Use the direction changes to form a prediction. Check it with other
seeds and a broader draw.

For a diagnostic, inspect the range of medians as well as the cost.
For example, look at repetition recognition and the space taken by
reply buffers at different probe widths.

```sh
python3 tools/decision.py widths --vary probes --base 128 strategy=ikeaht \
  --metrics raw.avoided/requests,raw.observations,raw.reconstruction_bytes
```

A plain metric uses the summary field with its existing units.
`raw.FIELD` takes the median of a nonnegative integer column over
measured rotations. `raw.COUNT/TOTAL` divides within each rotation
first. A missing column, negative sentinel or nonpositive denominator
in any measured rotation leaves the observation unavailable for that
cell. The range and coverage count refer to cells with a value.
Warmup stays outside all these estimates. Use `--output` to keep the
matched diagnostics. A counter must have the same meaning on both
sides to compare it. An uninstrumented arm cannot tell us how often
a particular event occurred.

## Is there room for a controller?

```sh
python3 tools/decision.py widths strategy=ikeaht --vary probes --base 128 \
  --choices 64,256 --by workers --check check-widths
```

Name the fixed alternatives on one comparison axis. Every case must
offer every choice. Here a fixed width of 128 is the base. Both of the
other widths can be slower than that base on the same case. The best **fixed** choice maximizes geometric mean speedup
across the discovery group. **Per case** picks the fastest observed
alternative separately on each case. This optimistic comparison knows
measurements in advance and pays nothing to switch. A value below
one is possible when the base adapts within a case. The counts
above noise use the usual screen *after* selection and can therefore
be optimistic too.

`--check` prices the discovery winner on matching settings under new
seeds. It also picks an alternative for each full setting from the
discovery observations of that setting, aggregating across seeds if
repeated, and evaluates those choices on the confirmation only. It
does not learn a general rule for unseen settings. With `--by`, repeat
the calculation within each listed group. Selection uses raw speedup.
Supply `--metrics` for the individual comparisons and any control
adjustments as well. A held-out gain still has to pay for observation,
recognition and response delay on a real changing stream.
