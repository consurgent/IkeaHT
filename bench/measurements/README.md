# Evidence behind the performance guide

[Reproduce a comparison](../Reproduce.md) · [Identify the data](../Inputs.md) ·
[Check the clocks](../Survey.md#reading-the-evidence) · [Interpret the results](../../docs/Performance.md)

These are compact reports, in bytes and nanoseconds. Files with
`rss` columns give increases over the same process’s prepared input.
One MiB is 1,048,576 bytes. Each peak includes the high-water mark
even if a call releases pages before returning.

| Evidence | What a row covers | How to repeat |
|---|---|---|
| [Seven jobs and optional single-worker maps](../results.csv) | One API and worker count on one system and setting | [Named recipes](../Reproduce.md#repeat-a-comparison) |
| [Recorded columns](records.csv) | One input, team and map, including the cost to emit all pairs | [Prepare the columns](../Inputs.md#prepare-a-column), then `records` |
| [Queued lookups](queued.csv) | One call per key or one per span, with identical answers and completion | `queued` |
| [Single-worker submission](submission.csv) | One input and machine, both call shapes | [Hit-rate search](Checks.md#keys-as-they-arrive) |
| [Completion boundaries](completion.csv) | One placement, dependency pattern and group size | [Following links](Checks.md#following-links) |
| [Space across sizes](capacity.csv) | One of 128 combinations, five placements per map | `capacity` |
| [Writer count](readers.csv) | Storage for eight readers after retiring the original team | `readers` |
| [Pauses](pauses.csv) · [repeat](pauses-repeat.csv) | One input window and hint, 15 trials per map | [`pauses`](../Reproduce.md#growth-and-memory), twice with different tags |
| [Pause curve](intervals.csv) · [RAM curve](trajectory.csv) | One interval or position at 64 inputs per turn | Same `pauses` command |
| [Work after close](settlement.csv) | Stop at five different final populations | `settlement` |
| [Parallel service](growth.csv) | One or eight writers with quarter or full reservation | `growth` |
| [Key widths](packing.csv) | One type, reservation, map and position | [`packing`](../Reproduce.md#key-widths-and-reservation) |
| [Freeze and scan](phases.csv) | One turn of a [repeated read phase](#alternating-reads-and-updates) | Phase sequence below |
| [Short reports](cycles.csv) | A matched pair of update and read cycles | [Between two updates](Checks.md#between-two-updates) |

Unless the file names a machine, the measurements use Linux on a
Ryzen 9700X with Clang 21, `-O3 -march=native` and Boost 1.90.0.
The [figure generator](../../tools/figures.py) reads these files
directly. A local run collects its own confirmations. Timings and
physical memory depend on placement, allocation and system load.
See also the checks on [process order](Checks.md#run-order) and
[retained space after a change in values](Checks.md#the-same-counts-in-a-different-order).

## Live index space

In [results.csv](../results.csv) filter to Ryzen, exclude `peers` and
match on recipe, case and **equal** worker count. Take `frozen` where
available, otherwise `ikeaht`, against `boost`. The chart uses the
geometric mean of each side’s requested bytes within each row. Group
by job, splitting reads at 52,127 and 2,800,417 keys. The two build
reservations, for example, share one row.

Compute `1 − IkeaHT bytes / Boost bytes` for each setting. The median
of the 15 savings is 43.56% at one worker and 43.51% at eight. Computing
the saving on each of the eight rows instead gives 47.90% and 46.46%.
For [reader sizing](readers.csv), compare against the corresponding
eight-worker `boost` read with 52,127 keys. The index has the same
population and field widths. Only the number of IkeaHT builders varies
in that control.

## Physical space

* [Capacity](capacity.csv) gives peak and final process RSS increases
  with identical worker counts, widths, hints and keys. For each
  setting take the median over five fresh child processes for each
  map, then the percentage saving. Each hint and team has 32 savings.
  [The inputs](../Inputs.md#controlled-streams) give all eight sizes.
* [Recorded counts](records.csv) pairs each timing with a separate
  memory pass. Both include producing the complete histogram and
  disposal. `peak_rss` includes workers and the touched output pages.
  `output_rss` is sampled after enumeration with the map still live.
  `bytes` counts the requested index alone at that point. The output
  reserves room for every input and writes `output_bytes` bytes.
  The replay checks every pair after sampling. Building the reference
  answer beforehand can change which freed blocks the allocator keeps.
* [Trajectory](trajectory.csv) records the first 16,384 inputs every
  256 rows, then every 4,096. `end` counts rows submitted. `live`
  counts committed keys. The observations fall on complete waves.
  The curve uses median RSS across five placements. A stem marks the
  first sample reporting a new high above the current resident size.
  The large dot marks each map’s highest peak. Each marker locates
  an interval, without measuring the peak’s duration.
  `bytes` during migration can include two entire virtual mappings.
  Uncommitted and discarded pages consume no resident space there.

## Packing

The [memory driver](../trajectory.cpp) replays 8,388,608 shuffled,
distinct keys in spans of 64. `u64` uses full-width pairs.
`u32` and `u32-in-u64` use the same pairs of 32-bit numbers with
different API types. `set32` inserts the keys into native sets.
The [reducer](../../tools/measurements.py) checks stream identity
across reservations, maps and the two interfaces. Use the same
five placement seeds for each.

In [packing.csv](packing.csv) the four `insert` checkpoints are
4,718,592 rows, 5,111,808, another 4,096 rows and 6,291,456.
The first and last are 75% full on either side of the change to
262,144 buckets for an unreserved build. `reserve=75` starts with
room for the last checkpoint. The final row per build measures
all 8,388,608 entries after settlement. `key_bytes` and
`packed_value_bytes` are front-slot widths. Zero is a valid width.
A blank indicates that the field does not apply to the participant.

## Parallel service

The [current comparison](growth.csv) uses the matched native Boost
control at every submission boundary. The **longest submission**
includes waiting for credit, page faults and any execution or
migration during that call. Time through setup, explicit progress
and final maintenance has separate columns. The three timed trials
in each of five walks follow a warm-up. The [growth and memory recipe](../Reproduce.md#growth-and-memory)
explains the difference between maxima by interval and by build.

Each line combines one and eight workers with quarter and full
reservation for 237,702 submissions, including tails. Progress and
maintenance show the maximum and the number of calls. Only the first
row enters the matched Boost comparison. The others show variation
across runs and systems with the same IkeaHT headers.

| System | Submissions over 200 µs | Longest submission | Progress | Maintenance |
|---|---:|---:|---:|---:|
| Ryzen · Clang · [matched comparison](growth.csv) | 348 | 1.91 ms | 54 µs / 125,265 | 94 µs / 8,513 |
| Ryzen · Clang · earlier replay | 346 | 4.43 ms | 39 µs / 105,232 | 27 µs / 8,622 |
| Ryzen · Clang | 383 | 3.54 ms | 61 µs / 130,168 | 34 µs / 8,444 |
| Ryzen · GCC | 371 | 3.61 ms | 52 µs / 145,859 | 27 µs / 8,465 |
| Graviton4 · Clang | 579 | 2.68 ms | 87 µs / 104,136 | 55 µs / 8,699 |

The 4.43 ms submission began at offset 768 on one of eight writers,
with all 2,031,031 entries reserved. In the matched comparison, 272
of 348 long submissions had full reservation and 347 started before
offset 65,536 on their writer. Those counts overlap. A timer around
submission includes first touch, service, waits and scheduling.

The highest process RSS increase relative to the larger endpoint
increase was 1.08× on Ryzen Clang and 1.03× on Graviton4. Relative to
**table storage alone**, the highest increases were 1.37× and 3.92×.
That second ratio was largest on the smallest eight-worker build on
both systems. A process can retain pages for its threads and allocator
even after they finish. A modest peak over the endpoint can still mean
a large working set. Measure inside the intended thread pool.

## Alternating reads and updates

[phases.csv](phases.csv) is a supplementary timing log. It uses
a fixed operation sequence rather than randomized rotation, so it
does not enter the throughput figure. There is no separate recipe
in `evaluate.py`. To repeat the sequence in a client, use eight
workers and 1,889,653 key/value pairs of unsigned 64-bit integers.
Use the seed in the row both for placement and for the inputs.
Key `i` is [`scramble`](../application.hpp) of `seed * 104729 + i`
and the starting value is `16 + i`. Reserve for all pairs and settle.

Each of the three turns per seed starts with a mutable team. Split
each column into contiguous worker ranges, submit a span per worker
and drive to completion. The clock starts with all workers ready.
Read in reverse insertion order twice. Freeze, retire the transport
on worker zero, then repeat both reads directly. Unfreeze with eight
writers and increment every value. The file reports the first pass
in each mode. `switch_ns` sums freeze, retirement and unfreeze. It
excludes queries and updates. Mutable always comes first, so these
two sets of times can inherit different cache states.

On the first and third turns, measure whole and partition scans
before the reads while mutable and again before unfreezing. Only
the mutable scans are tabulated. An additional read with the input
already routed to its owners precedes the ordinary mutable reads
on all turns. Validate output after each stage. The scan clock
includes allocation and, when needed, combining the results.
For `vector` reserve for the entire table on one receiver. For
`parts` reserve 105% of each worker’s expected share plus 128 rows.
`contiguous` adds copying the pieces into one final vector. `fold`
sums `key ^ value`, and `fold_parts` sums each worker’s subtotal.

On Ryzen the medians were 1.17 ns per row for one receiver, 0.80
for independent vectors and 1.82 when concatenating them. Reducing
subtotals cost 0.28 ns per row against 0.76 for one sum. A consumer
that can process the pieces separately has a different decision from
one that needs a single output.
