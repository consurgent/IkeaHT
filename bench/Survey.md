# Running a custom survey

Start with the [quick comparison](README.md) for a compiler check or
[the workload recipes](Reproduce.md) for the published panels.
Here you can choose dimensions and cost measures directly.

[Drivers](#choose-a-workload) · [Rotation](#draw-rotate-and-challenge-a-result) ·
[Boost](#what-boost-does) · [Inputs](#specify-the-input) ·
[Sampling](#walks-cells-and-samples) · [Metrics](#reading-the-evidence)

Run the commands below from the source root. Use Linux, a C++20 compiler,
GNU Make and Python 3.11 or later. Each capture needs a new name. The
[single-worker driver](Slice.md) also builds on Windows.

On macOS use `make operators` with the same Boost settings as below,
then `python3 tools/check_callers.py build`. This builds all comparisons
except the Linux service measurements (`growth`, `resize`, `freeze`).
Leave `pmu`, `placement` and `--cpus` unset. macOS schedules the workers
and can move them between core types during a run.

## Measure maintenance on Linux

A **pause** measures how long the calling thread stays inside one
call before it can run other application code. A deferred request
can span many such calls. Its **latency** runs through completion
or delivery. The build jobs have no result visitor and do not time
individual request latency.

For one short check, expose a caller to automatic growth and to a
fully reserved build on the same input. Use the Boost headers
[described below](#compare-implementations).

```sh
make -j4 build/benchmark/service test-survey
python3 tools/survey.py reservation job=growth workers=1 entries=154987,412351 \
  reserve=0,100 window=64 --cross reserve --walks 2 --balance --samples 3 --seed 618253
```

Read `submit_max_ns`, `submit_over200` and `submit_calls` together
in `runs/reservation/summary.csv`. The clock starts just before a
submission and stops at return. At `window=1` this means one queued
assignment for IkeaHT and one `insert_or_assign` for Boost. With a
larger window it means one span and the corresponding loop of native
assignments. Each IkeaHT producer closes once at the end and services
the team until completion. A Boost assignment completes on return.
Use `job=build` for throughput without the per-call clock reads.

Both participants use a fresh child process per sample. The setup
clock covers creation and reservation. IkeaHT can allocate storage
during submission, so also check the first 65,536 inputs per worker
(`early_submit_over200`). The caller can regain control while a
migration remains in progress. `remaining_ns` charges the team's
interval after the last producer finishes, including settlement checks.
`maintenance_calls` and `maintenance_max_ns` give the number and
longest duration of the explicit maintenance turns in that interval.
Migration inside submissions counts in the submission times.

With one producer, `submit_peaks` in the raw CSV preserves the
start offset and duration of the longest submission starting in
each successive 16,384-row interval. Each `offset/ns` pair ends in
`|`. For the [published replay](Reproduce.md#growth-and-memory),
the `trajectory` driver uses the same keys in a separate process.
It leaves the handle open while sampling after 256-row boundaries
up to 16,384 rows, then after every 4,096. A partial wave can leave
`live` below `submitted` in other configurations. It checks every
final key and payload on both maps.

## Compare implementations

Make uses the verified headers under `build/boost_1_90_0` after the
[quick comparison](README.md#one-short-comparison). To use another
copy, point `BOOST` at a directory containing the `boost/` headers from
[Boost 1.90.0](https://www.boost.org/releases/1.90.0/). The
[source job](../.github/workflows/check.yml) includes download and checksum
commands. With an unpacked tree at the source root and at least two
available logical CPUs, compare individually queued lookups with spans.

```sh
export BOOST="$PWD/boost_1_90_0"
make -j4 benchmark test-benchmark
python3 tools/survey.py lookup job=slice task=read \
  entries=133339,209759 requests=271019 hit=5,95 window=1,2039 \
  --cross hit,window --balance --walks 2 --samples 4 --seed 571037
python3 tools/decision.py lookup --base boost --by window,hit
```

The same compiler and target flags apply to the participants. The Makefile
defaults to `-O3 -march=native`. Start a fresh `BUILD` directory when changing
compilers, targets or flags. Pass `--binary DIR/benchmark` for a custom build.
The default is `build/benchmark`. Each driver also accepts `--help`.

## Choose a workload

| Question | Job | Driver | Comparisons |
|---|---|---|---|
| What does one worker pay for submission, execution and settlement? | [`slice`](Slice.md) | `slice` | IkeaHT and Boost flat, optional Abseil and Folly |
| How fast can a team fill an output column? | `read` | `ownership` | Mutable owners, frozen direct readers, Boost flat and concurrent |
| Can it increment shared counters? | `count` | `ownership` | IkeaHT and native Boost updates on existing keys |
| How fast can it build a usable map? | `build` | `ownership` | Contiguous input slices, including reservation and final maintenance |
| What stalls service during growth? | `growth` | `service` | IkeaHT and native flat or concurrent Boost assignment |
| What does changing owners cost? | `resize` | `service` | Keep pages (`keep`) or insert the original input again (`rebuild`) |
| What does freezing cost? | `freeze` | `service` | Direct transition (`readers`) or mutable reassignment before freezing (`resize_first`) |
| Which table suits my operator? | [`group`, `join`, `bfs`, `text`](Operators.md) | `applications` | Complete jobs using native map APIs |

`python3 tools/survey.py --help` lists the axes and their defaults.
The default drivers include the applicable Boost operations. To restrict a run, pass
`--arms ikeaht,frozen,boost`, for example. All named strategies must
be valid for every cell. The `ikeaht` arm uses mutable storage. The `frozen` arm uses
the same interface on an immutable index. Both pay for every worker
that serves the job. A frozen reader can finish independently.

* `window` controls submission. One queues individual requests. Larger
  values bound a span. One read pass closes once per worker.
* `width` is the box capacity and `depth` is the number of credits
  for each producer and owner pair. `probes` limits the execution wave.
  Width and probes range from 1 to 256, depth starts at two.
* For resize and freeze, build on `origin` workers, then transition to
  `workers` and settle. Both `keep` and `resize_first` need at least one
  existing region family per destination owner. Use `--arms readers` to
  study independent reader counts. `build_call` records how the service
  driver populated its table.
* `pmu=1` requests a Linux perf event group on each worker. The counters
  have to be available together. Keep the setting identical across the
  runs you compare.

## Draw, rotate and challenge a result

Vary membership from zero to all hits. At each visited level, test the
same workload with one worker and two. The survey tries up to five of
the 21 offered levels in each walk. A fresh query block in every
rotation limits the effect of replaying the same addresses.

```sh
python3 tools/survey.py queries job=read --walks 5 --balance --samples 4 \
  workers=1,2 --cross workers --follow hit hit=0..100+5 --points 5 \
  entries=190031,810119,3109879 requests=371017 stream=independent \
  --focus frozen --seed 371024
python3 tools/survey.py followup --replay queries --fresh .2 --seed 839017 --samples 4
python3 tools/survey.py independent --replay followup --confirm --seed 917349 --samples 4
python3 tools/decision.py followup --base boost --by workers --check independent
python3 tools/survey.py queries --report | cmp - runs/queries/summary.csv
```

The replay keeps four complete walks and explores a fifth. Confirmation
retains the settings of that replay with fresh seeds. Inspect covered
ranges and the number of independent seeds in [the report](Decision.md).
A new seed can retest a result without reaching a new kind of workload.

Each capture holds the following files.

* `manifest.json` records the proposed design, visited cells, executable
  and input hashes, CPU assignments, command, elapsed time and raw file
  checksums. The revision is the checkout at invocation. Record compiler
  and link flags and preserve the executable for comparisons across builds.
* `w0000-000.csv` holds the first cell's raw measurements, with one row per
  participant in each rotation. `--report` checks these files and recomputes
  `summary.csv` without running a benchmark.
* When earlier matching observations exist, look for `changes.csv` and
  `recheck.json`. A historical cost increase points in the opposite direction
  from a speedup in the decision report.

## What Boost does

The `boost_api` column records the timed operation. **Flat** means
`boost::unordered_flat_map` and **concurrent** means
`boost::concurrent_flat_map`. Each holds the whole index.

| Work | `boost` | Additional comparison |
|---|---|---|
| Immutable reads, including joins, text and adjacency | Flat `find` with any number of readers | On a team, `boost_cvisit` uses concurrent visitation. Applications also compare `boost_move` with the same parallel build followed by native conversion to flat. |
| Increment existing counters | Flat `find` on one worker. Concurrent `visit(key, fn)` for individual requests and `visit(first, last, fn)` for spans on a team | `boost_scalar` repeats the same parallel span a key at a time |
| Build from keys and payloads | Flat or concurrent `insert_or_assign` | Check reservation, setup and remaining maintenance on both sides |
| Group and enumerate | Flat subscript or concurrent `try_emplace_or_visit`, then iteration or `cvisit_all` | Every event enters the map. A key can be new or already present. |

Boost [recommends ranges of at least `bulk_visit_size`](https://www.boost.org/doc/libs/latest/libs/unordered/doc/html/unordered/reference/concurrent_flat_map.html)
(16 in the measured 1.90 headers). Use the actual window and tail even
when shorter. Range visits operate only on existing keys. Range insert
does not overwrite a present value, and 1.90's range insert-or-visit
loops over individual emplacements. An upsert needs different semantics
from an increment on an existing counter.

In [read-only applications](Operators.md), compare construction and
reuse separately. `boost` builds on one thread. `boost_cvisit` builds
a single concurrent map across the team. `boost_move` also builds it
in parallel, then passes it by move to the flat map constructor. The
conversion, shutdown of the old map and freeze of IkeaHT are included
in the relevant setup times. `boost_api` names the probe. For a lookup
on an already populated map (`job=read`), both flat builds would
measure the same `find`, so only `boost` supplies that case.

On counts each implementation starts from a separate populated index.
Every occurrence increments its key. The driver checks every final
value after each rotation. For indexed output, `boost_cvisit`
uses the match order of the measured 1.90 implementation. It walks the
input to place matches and fill every missing position, including the
last partial window, on the clock. It rejects inconsistent order and
checks the full output. No index or hit information is supplied to it.

Read and count clocks cover worker calls through completion, including
handle setup, delivery and closing. The populated indexes survive the
rotations. Build clocks include reservation, first touch and outstanding
maintenance through a usable result. Population and all final values are
checked afterwards. Validation and disposal of the built map are outside
that interval for everyone. A group produces a result column and includes
disposal of its temporary index. Thread launch is reported separately.

```sh
make -j4 test-benchmark
python3 tools/survey.py visits job=count workers=2 --cross workers \
  window=1,2,8,15,16,31,32,128,2039 --follow window --points 6 \
  entries=97117,831427 requests=200113 repeats=1,5 spacing=1,13 --walks 5 --balance \
  --focus boost --seed 995061 --samples 5
python3 tools/decision.py visits --base boost --by window
```

Default comparisons include both parallel count calls wherever there
is a span. For a sampled range with several controls, show how each
fared on the same cells. A single-key visit alone cannot establish
the parallel throughput of the concurrent container.

## Specify the input

On reads and counts, `domain=dense` names consecutive rows. `spaced`
interleaves live and absent keys. `wide` spreads them across a 64-bit
domain. `split_misses` and `far_misses` move half or all of the absent
pool outside the live numerical range. The distinction matters for
implementations that can reject a key by range alone. The driver
generates the entire input before splitting it between workers.

Use `repeats` to repeat each membership decision. With `spacing=1` the
copies form a run. At larger spacings, repeat a block of that length.
`skew` gives the percentage of draws aimed at the first `hot` keys of
the corresponding pool. A positive `phase` alternates that many rows
of the requested pattern with a uniform phase, advancing the hot subset
between repetitions. Inspect measured membership and repetition. The
duplicate counter works on consecutive chunks of at most 256 requests
within each producer, independent of the chosen execution width.

## Walks, cells and samples

* A **walk** draws a placement and the settings held fixed. Cross
  selected axes to price each alternative on matching inputs. Each
  distinct combination is a **cell**. The order is shuffled. Input
  traces and public placement seeds match across arms. Private
  overflow salts remain independent.
* Rotate which table goes first across walks, including index setup
  for read applications. Each retained seed keeps its starting position
  on replay (the manifest records `starts`). Within a cell, rotate again
  on each pass. Keep the first pass separately, then
  collect `--samples` more paired rotations. `stream=independent` redraws
  the query block at each rotation. The default `repeat` reuses it.
  `absent` sets the rejected-key pool size. Zero uses the table size.
  Use `--seconds` to stop after a whole walk. One always runs. Size the
  walk accordingly. `--timeout` caps one cell and aborts an unfinished
  comparison. Partial walks stay out of reports and replay.
* Without `--follow`, enumerate the requested cross-product in each
  walk. With it, follow an ordered grid. Keep the complete set of
  crossed companions at each visited level. `--points` limits levels,
  not individual cells. A six-point search with four companions costs
  24 cells. Use `--plan` for the candidate grid, including levels an
  adaptive run might skip. In the manifest, `coverage` shows offered and
  visited levels and why each was chosen.
* `--goal balanced` checks both ends, bisects changes or winner reversals
  beyond the observed noise, gallops through smooth regions and spends
  every fifth probe on a randomized anchor in a wide unvisited interval.
  `change` concentrates on transitions. `speed` spreads initial probes
  before refining near fast levels. `even` is a spacing control.
  `--focus ikeaht` can restrict the signal to one treatment and its
  relative speeds. A missed pocket can remain invisible to all of them.
* Pin automatically with `placement=compact` (default), `spread` across
  cache domains, `siblings` on SMT pairs or `number` in CPU number order.
  Alternatively use `--cpus 0,8` or another explicit list. Check the
  realized CPU masks, core, LLC and NUMA counts. Two policies can
  produce identical placements. The combined L2 and L3 capacities
  count each reported shared cache once.
* Use `--replay NAME` to keep about 80% of the complete walks and
  replace the rest with fresh draws. Rounded to whole walks, a very
  small replay can have no fresh draws. Retained walks replay the
  actual visited levels. A fresh adaptive walk searches again.
  Replays inherit the original `--samples` count. An explicit count
  overrides it. Keep the same count for a paired confirmation.
  `--fresh 0` keeps every cell. `--confirm` keeps coordinates but
  changes the seeds, including their effect on inputs. `--exact FILE`
  accepts a JSON array of cells or walks, each cell with its full set
  of dimensions and seed. Exact inputs refresh seeds only.
* For a physical deletion experiment use `--build base=PATH --build
  simpler=PATH`. Each path is an executable or a directory containing
  the drivers. This automatically crosses the `variant` dimension.
  Variants of a drawn coordinate run next to each other in shuffled
  order. They are separate processes. Preserve and compare control
  motion too. This requires no ablation switches in the library.
  Supply the same names on replay. To change participants, export
  the workload coordinates without `variant` once per comparison
  and use `--exact` with the new builds.

## Reading the evidence

The [decision reader](Decision.md) compares alternatives on matched
inputs, screens for reversals and checks them against held-out walks.

`ns` is the median wall time per input across the whole team. Smaller
is faster. `cpu_ns` sums participating thread time per input.
`launch_ns` includes thread launch and joining. `worker_wall_ns` and
`worker_cpu_ns`, where available, are absolute median intervals per
worker in pin order, separated by a vertical bar. Synchronization can
equalize wall times. Check CPU use, work assigned and the participation
rules before inferring fairness. `mad` is median absolute deviation
relative to the median. `vs_NAME` is the median of paired time ratios
(reference time divided by this arm's time). Above one favors this
arm. `wins_NAME` counts faster paired rotations and `mad_NAME` describes
the relative dispersion of their ratios. Pair before summarizing.
Rotations within one placement are correlated. Independent placements
and workload families carry more evidence than additional repeats.

On mutable teams, `boxes` counts published boxes and `blocked` counts
claims that waited for space on a lane. A wait can span many turns.
To reproduce waits per 100 boxes in the [scaling discussion](../docs/Performance.md#scaling-across-machines),
filter the confirmation summary to eight workers and `strategy=ikeaht`.
Within one treatment (such as `reserve=100` for `build`), divide the
sum of `blocked` by the sum of `boxes` and multiply by 100. A local
worker or a frozen reader uses no boxes.

For repeated reads and application jobs, `first_ns` measures the first
pass, including any learning. `phase_ns` averages all passes including
that one. For retained application indexes, `first_with_build_ns` and
`phase_with_build_ns` add construction once. See [the operator guide](Operators.md)
for the denominators and diagnostic counters.

`allocated` is a requested footprint, independent of RSS. For IkeaHT
compare `storage_bytes` and its subsets `ctrl_bytes` and
`overflow_bytes` to the active cache capacities. `spills` counts
entries in the active overflow arrays. `storage_l2`, `ctrl_l2`,
`storage_l3` and `ctrl_l3` compare sizes against exposed cache capacity.
Actual residency depends on the access pattern and competing work.
For map jobs `capacity` counts front slots or native buckets and
`load_fraction` divides total population by this capacity. During
migration this is the load the destination must support. `source_entries`
still reside in its predecessor. `key_bytes` and `packed_value_bytes`
give the suffix and payload widths in the destination. A zero-byte suffix
is possible. A blank width in summaries means unavailable.
A zero in a component the adapter cannot observe means unavailable.
Use `allocated` to compare containers and the service jobs to observe
the physical memory of a process. For the code size of the linked
application, run the [separate client audit](../docs/Integration.md#what-does-a-linked-client-cost).

Service samples start in a fresh process. Subtract the RSS after
input setup from the peak. Divide by the larger input-adjusted
endpoint for `peak_factor` and by the settled table's requested
`storage_bytes` for `peak_to_storage`. The latter keeps persistent
transport and worker scratch out of the denominator. It can fall
below one for a sparsely touched reservation. Neither measure
isolates allocator or thread overhead. Take the median of individual
ratios and preserve the largest with a `max_` prefix.

For submit, close, progress and maintenance keep the maximum elapsed
nanoseconds and total calls over 100 and 200 µs alongside the number
of exposures. A zero exposure count means the step never ran inside
the measurement.
Submission can include service while waiting for credit. Progress can
include completion. None of these intervals is just kernel time.

When there is a matching replay, previous run, stable `--anchor NAME`
or crossed build, inspect `changes.csv`. Its factors are new cost
divided by old cost. Larger than one means higher cost. Compare
exact traces, seeds, file inputs and affinity. `control_adjusted`
divides the timing factor by the median movement of the other arms.
The priority column ranks leads. It does not report statistical
significance. Investigate `recheck.json` with `--exact`, the original
arms, sample count and any named datasets or builds. First reproduce
the conditions. Then confirm with fresh inputs. A large unconfirmed
shift is a reason to investigate timing conditions, even when it
reverses on the next run.
