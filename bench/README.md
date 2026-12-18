# Comparing hash tables

Run from the source root on Linux or macOS with a C++20 compiler,
GNU Make and Python 3.11 or later. Each comparison checks its answers
before reporting timings.

[Quick comparison](#one-short-comparison) · [What's in each map](Inputs.md) ·
[Repeat a measurement](Reproduce.md) · [Use your own data](#try-a-different-workload)

## One short comparison

```sh
python3 tools/evaluate.py quick --fetch-boost
```

This downloads and checks the Boost 1.90.0 archive, extracts its
headers under `build/` and builds just the application driver. It needs
`curl`, `tar` and bzip2. With the headers on hand, the offline command is
`BOOST=/path/to/boost_1_90_0 python3 tools/evaluate.py quick`.

The two maps count customer events, emit every group and dispose of the
map. Read two rows with the same event and worker counts. **ms** is
elapsed time, **CPU ms** sums the work of the participating threads
and **MiB** is requested table and worker memory before disposal. The
first pair uses one worker and Boost flat. The second uses two workers
and Boost concurrent flat. Two short streams check the setup. The
[full grouping panel](Reproduce.md#repeat-a-comparison) varies input
length, changes seeds and includes four and eight workers.

## Check the figures

To measure a job with one public input, [count byte patterns in a
Wikipedia sample](Inputs.md#prepare-a-column). The recipe also measures
peak RAM on Linux. To redraw all the charts from the results in this
checkout, use Python alone.

```sh
python3 tools/figures.py
```

The command writes SVGs to `build/figures`. Compare them with the
published files in `docs/figures` or open each figure with its explanation.

| Figure | Numbers | Recipes |
|---|---|---|
| [Overview](../README.md#throughput), [all settings](../docs/Performance.md#throughput-by-workload) and [live space](../docs/Performance.md#space-for-a-live-index) | [Seven operators](results.csv) | [All seven on one machine](Reproduce.md#throughput-on-one-machine) |
| [Scaling](../docs/Performance.md#scaling-across-machines) | [Build](results.csv) | `build` |
| [Counting recorded IDs](../docs/Performance.md#counting-recorded-events) | [Ten columns](measurements/records.csv) | [`records`](Inputs.md#prepare-a-column) |
| [Peak RAM and pauses](../README.md#growing-from-empty) | [Memory](measurements/trajectory.csv), [maxima](measurements/pauses.csv) and [intervals](measurements/intervals.csv) | [`pauses`](Reproduce.md#growth-and-memory) |
| [Table load and resident bytes per entry](../docs/Performance.md#load-and-resident-bytes-per-entry) | [Growth replay](measurements/trajectory.csv) | [`pauses`](Reproduce.md#growth-and-memory) |

The [measurement index](measurements/README.md) connects the other
published comparisons to their inputs and commands. The compact and
detailed throughput figures share the same results.

## Try a different workload

For example, point the grouping driver at a column of at least 200,000
customer IDs, unsigned 64-bit little-endian, one after another with no
header. The quick comparison above built this driver.

```sh
python3 tools/survey.py my-counts job=group workers=1,2 requests=200000 \
  labels=original order=recorded dataset=mine --data mine=ids.u64 \
  --cross workers --walks 3 --samples 5 --seed 326277
python3 tools/decision.py my-counts --base boost --by workers
```

The result lives in `runs/my-counts/summary.csv`. Use a fresh name
to save another draw. [The survey guide](Survey.md) covers rotation,
adaptive search, exact replay, input distributions and memory accounting.

| To inspect | Start here |
|---|---|
| Timing boundaries, native operations and result checks | [Boost calls](Survey.md#what-boost-does) and [the driver list](Survey.md#choose-a-workload) |
| Grouping, joins, passage matching and graph traversal | [Operators](Operators.md) |
| One worker, including optional Abseil and Folly | [Single-worker comparisons](Slice.md) |
| Growth, maintenance and service pauses on Linux | [Service measurements](Survey.md#measure-maintenance-on-linux) |
| What changed, where it crosses over and whether it repeated | [Decision reports](Decision.md) |
