# Reproducing the comparisons

[Find a workload](Inputs.md) · [Growth and memory](#growth-and-memory) ·
[All seven jobs](#throughput-on-one-machine) · [Redraw a figure](#redraw-a-figure)

From the source root, run named workloads. This example needs
eight available logical CPUs and compares index construction and
grouping at 1, 2, 4 and 8.

```sh
python3 tools/evaluate.py build group --tag report --fetch-boost
python3 tools/results.py --tag report
```

The first command builds both drivers and runs the initial draw
and independent confirmation. The second prints the confirmed numbers
in the same format as [results.csv](results.csv). For a fast check on
two CPUs, start with [quick](README.md#one-short-comparison).

## Repeat a comparison

Choose any recipe below. Several names can share a command.
Use Linux or macOS with Python 3.11+, GNU Make and a C++20 compiler.
Omit `--fetch-boost` when `BOOST` is set to the Boost 1.90.0 include
directory or the verified download is in `build/boost_1_90_0`.
Use a new `--tag` when repeating any recipe. Omit it to use the clock.

| Recipe | What changes together on each trace | Timed rotations |
|---|---|---:|
| `build` | 25% and 100% reservation, 1/2/4/8 workers | 6 |
| `group` | Count events from empty and emit every result, 1/2/4/8 workers | 6 |
| `count` | Uniform and skewed increments of existing counters, 1/8 workers | 6 |
| `lookup` | Two table sizes, 5% and 95% hits, 1/2/4/8 workers | 4 |
| `join` | Select 7% or all of an event stream, 1/8 workers | 5 |
| `graph` | Three BFS levels or a whole component, 1/8 workers | 5 |
| `text` | Held-out book or excerpts from the index, 1/8 workers | 5 |
| `peers` | Four single-worker streams, including [Abseil and Folly](Slice.md#comparing-abseil-and-f14) | 6 |
| `pauses` | From empty to 2,097,152, with and without reservation, 1/64/256 rows per turn, Linux | 3 |
| `settlement` | Stop near the last resize, one worker on Linux | 3 |
| `growth` | Service pauses and physical memory, 25%/100% reservation, 1/8 workers on Linux | 3 |
| `capacity` | Peak and final RAM across 128 combinations of size, packing, reservation and team on Linux | 1 |
| `readers` | One, two, four or eight builders for eight frozen readers, Linux | 2 |
| `records` | Group [ten source columns](Inputs.md#all-ten-columns), 1/8 workers. Peak RAM on Linux | 3 |
| `queued` | Same queries submitted individually and in spans of 2,048, 1/8 workers | 4 |
| `adaptive` | Membership search crossed with individual and span submission, 1 worker | 4 |

[The throughput figure](#throughput-on-one-machine) needs `build` through
`text`. For the scaling figure, `build` suffices. Recipes below `peers`
produce their own reports outside `results.csv`. Use `--show` to see
the exact workload dimensions, seeds and underlying commands without
compiling or timing anything. For example, the following prints the
commands for a local read comparison.

```sh
python3 tools/evaluate.py lookup --show --tag local
```

The executable names and defaults are in [Survey.md](Survey.md#compare-implementations).
A change to the compiler, options or Boost headers needs a new build
directory. To use an existing build rather than invoking Make, pass
`--binary DIR/benchmark`. Each manifest includes hashes of the actual
executables. Keep the commands, compiler versions and binaries with the
run when making a comparison across builds.

## Growth and memory

On Linux the pause and growth figures take one command. For quiet
measurements use a free core and its normal clock policy. The process
must have access to `/proc/self/smaps_rollup`.

```sh
python3 tools/evaluate.py pauses --tag report --fetch-boost
python3 tools/figures.py --growth runs/report-pauses-check/report --out build/local-figures
```

Read `runs/report-pauses-check/report/pauses.csv`. For each boundary
and reservation, `median_max_ns` is the median of 15 run maxima
(five placements × three trials). `submit_max_ns` is the worst of all
calls. `submit_calls` gives its exposure. The preceding untabulated
rotation never enters these figures. Each arm gets a fresh child
process per trial. `ns` and `cpu_ns` come from the ordinary build
driver on matching traces, without per-call timers. It reuses the
benchmark process between builds.

* `intervals.csv` gives the median and worst of the 15 maxima in
  each successive 16,384-input range at 64 rows per turn.
  The maximum of the medians can differ from the median of the
  maxima.
* `trajectory.csv` summarizes five memory replays of each map with
  and without a size hint. The [driver](trajectory.cpp) snapshots
  requested bytes and RSS every 256 inputs up to 16,384, then every
  4,096. Subtract each child's RSS after preparing the input, then
  take medians at each position. The chart draws a stem if the running
  peak rises above the current sample. It marks that peak just once,
  at the end of the interval. A shorter spike below a previous high
  can go undetected. Raw replays and checksums live in `residency/`.
* `settlement` measures how many maintenance calls remain when input
  ends at five sizes. `growth` adds native concurrent assignment
  and peer service. In both reports `debt_max_ns` is the longest
  total settlement after all producers finish, including checks.
  `maintenance_max_ns` is the longest single maintenance call.
  [Service clocks](Survey.md#measure-maintenance-on-linux) distinguish
  time away from the caller from the latency of a request.

For the other space and submission comparisons use the same command
with `capacity`, `readers`, `records` or `queued` in place of `pauses`.
Each writes a same-named CSV to the confirmation's `report/` directory.
To reproduce an existing report from the saved raw files use
`python3 tools/measurements.py pauses report-pauses-check`. The
records recipe checks [each projected column](columns.sha256) before
starting. The recorded event order changes only by a circular shift.
On Linux, `records` measures RAM separately in fresh processes and
verifies the input and output against the timed counts. On macOS
the report includes time and requested bytes only.

### Key widths and reservation

Run this Linux comparison separately to follow the same 32-bit stream
through two different C++ map types and a set. A fourth stream uses
64-bit keys and values throughout. Each run inserts 8,388,608 unique
keys and verifies every answer. Allow about 1 GiB of free RAM.
Use `BOOST` as [above](#repeat-a-comparison).

```sh
make -j4 build/benchmark/trajectory
python3 tools/measurements.py packing report-packing --trajectory build/benchmark/trajectory
```

`runs/report-packing/report/packing.csv` gives median measurements
at [five positions](measurements/README.md#packing) across five seeds.
The complete series for each API and input is in `residency/`.
Omit `--trajectory` to recheck the files and recreate the report.
A single replay prints CSV directly, for example
`build/benchmark/trajectory types=u32 entries=8388608 reserve=75`.

## Throughput on one machine

These commands produce the two throughput views, the live-space
comparison and a construction curve for the local machine. They use
the same operator settings as the guide. Allow eight logical CPUs
and several minutes. Only `text` needs outside data, the plain text
of [Shakespeare's
collected works](https://www.gutenberg.org/ebooks/100) and
[Melville's Moby-Dick](https://www.gutenberg.org/ebooks/2701)
from Project Gutenberg.

```sh
mkdir -p build
curl -fLsS https://www.gutenberg.org/cache/epub/100/pg100.txt -o build/pg100.txt
curl -fLsS https://www.gutenberg.org/cache/epub/2701/pg2701.txt -o build/pg2701.txt
python3 tools/evaluate.py build group count lookup join graph text --tag local --fetch-boost
python3 tools/results.py --tag local > build/local.csv
python3 tools/figures.py --data build/local.csv --out build/local-figures
```

Open `build/local-figures/overview.svg` for the ranges and
`throughput.svg` in the same folder for each setting. To repeat the
text comparison alone, use `python3 tools/evaluate.py text --tag report`.

Use `--books DIR` for another location. For offline use the runner
also accepts `pg100.body` and `pg2701.body`. A body is the exact byte
sequence between the Gutenberg marker lines, excluding the lines
themselves. The runner [checks both hashes](../tools/evaluate.py)
before running. Another edition or different line endings deserve
their own [file-backed study](Operators.md#running-the-jobs).

The grouping and join fixtures are generated deterministically. To
prepare their columns independently, run
`python3 tools/evaluate.py group join --inputs-only`. A join looks up
amounts for the selected customers. The graph generator supplies
sparse vertex labels. The [operator guide](Operators.md) describes the
input distributions, setup, traversal and timed output work.

## Read the measurements

For `group --tag report`, start in `runs/report-group-check/`.
`manifest.json` records the walks, placement seeds, files, CPUs and
binary identity. `summary.csv` has one row per cell and native strategy.
The raw CSV files retain every sample. Rebuild the summary from the raw
files and compare it with the original without invoking the benchmark.

```sh
python3 tools/survey.py report-group-check --report | cmp - runs/report-group-check/summary.csv
python3 tools/decision.py report-group --base boost --by workers --check report-group-check
```

Five walks fix the settings across the treatments of interest. Other
dimensions are balanced independently. The confirmation repeats the
settings with new input and placement seeds. A cell starts with one
initial observation, followed by the timed rotations in the table.
Each map sees the same workload. The first map changes across walks.
See [native operations](Survey.md#what-boost-does) for the controls.

`results.py` checks the raw file hashes and requires complete, paired
confirmation walks. Each line in its output represents **one fixed
strategy at one worker count**, using a geometric mean over the five
walks. The `case` values are reservation percentage for builds, skew
percentage for counts, entries/hit percentage for lookups, selection
percentage for joins, hop limit for BFS (0 means full), source for
text or operation for the optional maps.

* `ns` and `cpu_ns` are elapsed and aggregate CPU nanoseconds per input.
  The unit is an edge for graph traversal and a 12-gram for text.
  Build and group charge the complete operation. Count and lookup start
  populated. The single-worker streams use the [slice clock](Slice.md).
* For join, graph and text, `ns` charges index construction once, the
  initial pass and all five timed passes, divided by all six passes'
  input count. `first_ns` charges construction and the first pass only.
  `warm_ns` is the median timed cost without construction in each walk.
* `bytes` is requested live space. It excludes allocator overhead and
  thread stacks. The graph index includes its edge and offset arrays.
  For resident memory and call maxima use [`pauses` or `growth`](#growth-and-memory) and the
  [service fields](Survey.md#reading-the-evidence).
* `low_vs_boost` and `high_vs_boost` bound the five paired speedups
  against `boost` at the **same worker count**. These are observed
  ranges. The [decision report](Decision.md) instead analyzes paired
  samples inside each cell and checks whether findings repeat.

## Redraw a figure

```sh
python3 tools/figures.py
python3 tools/results.py --tag report > build/report.csv
python3 tools/figures.py --data build/report.csv --out build/report-figures
```

The first line uses only the [recorded data](README.md#check-the-figures).
The next two use the confirmations from the `build group` command above.
The [scaling plot](../docs/Performance.md#scaling-across-machines)
needs only `build`.
For multiple machines, pass
`'machine A'=path/to/runs 'machine B'=other/runs` to `results.py` using
the same tag. Shared recipes must have identical cell settings and
input traces. The throughput plot shows the first three complete
suites. Scaling shows the first seven construction series. Memory uses
the first complete suite and compares `boost` at the same worker count,
including its concurrent configuration on parallel writes.

For a given worker budget the overview uses the fastest measured
**fixed** native Boost configuration within that budget, chosen over
all five walks. IkeaHT uses the stated worker count, with direct frozen
reads where available. A ratio above one favors IkeaHT. The comparator
can differ from `boost` at that count. Consult the absolute numbers
before exchanging CPU time for elapsed time.

The [growth](#growth-and-memory) and [source column](Inputs.md#prepare-a-column)
figures require memory measurements on Linux. After running either recipe, use its own
report as input. Use a short machine name for `--host`. A local draw
never fills missing series with results from the checkout.

```sh
python3 tools/figures.py --host "My CPU" --out build/local-figures \
  --records runs/report-records-check/report/records.csv
```

## Test a conclusion on new inputs

```sh
python3 tools/evaluate.py adaptive --tag vary --fetch-boost
```

This follows hit rate for five walks, visits up to five levels per
walk, retains four walks, draws one fresh walk and confirms the
resulting settings with new seeds. The search depends on measured
performance. Inspect the realized coverage before comparing two
machines. For a fixed replay, a diagnostic build or new input
distributions, continue with [the survey](Survey.md#draw-rotate-and-challenge-a-result).
