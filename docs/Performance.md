# Performance guide

With eight cores on Graviton4, building a text index and searching
it six times ran **2.32× as fast** with IkeaHT as with Boost. With
the index already built, Boost answered the same queries sooner.
[How often the index is reused](#how-many-passes-will-use-the-index)
can change which map saves time.

| Application decision | Start here |
|---|---|
| Divide the work among more cores | [Throughput by workload](#throughput-by-workload) · [Scaling](#scaling-across-machines) |
| Count events and return all groups | [Build and group](#building-and-grouping) · [Ten source columns](#counting-recorded-events) |
| Keep an index for later queries | [Sharing and freezing](#sharing-an-index) · [Reuse](#how-many-passes-will-use-the-index) |
| Submit keys as they arrive | [Individual calls and spans](#individual-calls-and-spans) · [Dependent lookups](#when-the-next-key-depends-on-the-answer) · [Four single-worker maps](#single-worker-streams) |
| Fit a growing table into a running application | [Peak RAM](#room-to-grow) · [Pauses](#time-away-from-the-application) · [Live space](#space-for-a-live-index) · [Key widths](#when-a-key-loses-a-byte) |

## Throughput by workload

Each [overview](../README.md#throughput) range spans one or two of the
rows below. For instance, on Ryzen eight workers update existing counters
**1.40×** as fast for uniform requests and **4.16×** as fast when four
keys attract 30% of updates. The best Boost choice changes too.

<picture>
  <source media="(max-width: 720px)" srcset="figures/throughput-stacked.svg">
  <img src="figures/throughput.svg" alt="IkeaHT’s throughput divided by Boost’s in 15 settings.
    For a fully reserved build, going from one worker to eight lifts
    the ratio from 1.63 to 6.02 on Ryzen 9700X, from 0.66 to 3.76
    on Graviton4 and from 0.66 to 2.18 on M4 Pro. With eight workers
    IkeaHT leads on all three for grouping, counter updates and passage
    matching. For passages from another book on Graviton4, the ratio
    rises from 0.78 to 2.32. Boost leads throughout on breadth-first search.
    Some gaps narrow. At 95% hits on Ryzen, IkeaHT’s lead for
    2.8 million keys shrinks from 2.70 to 1.90 times Boost’s rate.
    For 52,000 keys it shrinks from 1.13 to 1.06. With eight workers
    on Graviton4, joining all rows gives 0.88 times Boost’s throughput.
    Selecting 7% of rows lifts it to 1.16.">
</picture>

**One worker** uses the open circle and left number. **Eight workers**
use the filled circle and right number. At 1× both finish together.
Moving one grid line right doubles the ratio. A line leaning left
means that Boost gained more from the extra cores. Both maps might
still finish sooner.

At each endpoint Boost gets the fastest measured combination of native
operation and team size within that worker budget. Serial flat map is
always eligible. One choice has to serve all five paired inputs and
placements for a setting. The figures use geometric means across those
five, with [warm-up and repetition counts](../bench/Inputs.md#seven-operators)
specific to each job. See [absolute times and CPU costs](../bench/results.csv)
for every option, [how the clocks work](#reading-the-measurements)
or [run one comparison](../bench/Reproduce.md).

Build pays for a settled index. Group includes enumeration and disposal.
Count and Read start with populated maps. Join, breadth-first search
(BFS) and passage matching build once and run six passes. Read-only
jobs use frozen IkeaHT. Six workloads use generated data. Match looks
up excerpts from two books. A [separate comparison](#counting-recorded-events)
counts keys drawn from recorded requests and public datasets.

## Building and grouping

For a construction job, workers receive contiguous pieces of a shuffled
column of unique keys and values. The timer starts at setup and ends
with a usable, settled index. Reserving for the full input gives the
first row below. Reserving for a quarter exposes growth and migration.

For a grouping job, every event increments a customer count, creating it
if necessary. The timer includes setup, delivery of **every** key and
count to one output column and disposal of the temporary map. The five
generated streams contain 683,299–913,513 events and 242,837–254,128
distinct IDs. Each map reserves for 32% of the event count.

These are elapsed **ns per input**. Lower is faster. Boost uses
`unordered_flat_map` on one worker and `concurrent_flat_map` for shared
updates. IkeaHT uses the same table type in both cases.

| Machine and job | IkeaHT 1 | Boost 1 | IkeaHT 8 | Boost 8 |
|---|---:|---:|---:|---:|
| Ryzen 9700X · Build, full | 7.05 | 11.47 | 1.91 | 15.19 |
| Ryzen 9700X · Build, quarter | 16.81 | 18.20 | 3.22 | 26.25 |
| Ryzen 9700X · Group | 6.06 | 6.21 | 1.52 | 6.45 |
| Graviton4 · Build, full | 21.68 | 14.36 | 3.82 | 43.02 |
| Graviton4 · Build, quarter | 40.57 | 29.93 | 6.66 | 60.63 |
| Graviton4 · Group | 18.59 | 15.50 | 4.51 | 27.57 |
| M4 Pro · Build, full | 7.35 | 4.86 | 2.23 | 58.37 |
| M4 Pro · Build, quarter | 15.73 | 10.41 | 3.66 | 65.36 |
| M4 Pro · Group | 7.99 | 5.53 | 2.83 | 29.85 |

On M4 Pro, the fastest Boost build here uses **one** thread. Comparing
only eight-thread builds would put IkeaHT 26× ahead. Including serial
flat map gives 2.18×. It also changes the CPU trade-off. The IkeaHT
team spent 17.67 CPU ns per input against the serial map's 4.86.
Many concurrent queries sharing a machine can put a different price on
those cores than a single job waiting for a build.

If the keys already exist, Boost can update many counters in one range
`visit`. Eight workers on Ryzen took **1.61 ns/update** for uniform
traffic with that API, against 3.52 for individual visits and 1.14 for
IkeaHT. Directing 30% of updates at four keys raised the bulk time
to 8.73 and IkeaHT's to 1.38. These jobs count all occurrences,
including duplicates. [Native operations and clocks](../bench/Survey.md#what-boost-does)
explain why the grouping job uses a different operation.

## Counting recorded events

Suppose an engine has **2.5 million IDs** and needs a count for each
one. The same 19.07 MiB input budget can give very different jobs.
Two of Twitter’s recorded cache request streams illustrate the difference.

* In cluster 1 the requests name **12,157 objects**. The output fits
  in 190 KiB. Boost flat map on one worker finishes in 4.12 ms using
  1.68 MiB above the input. Eight IkeaHT workers reduce elapsed time to
  2.47 ms and spend 19.2 ms of CPU time. They need 4.46 MiB.
* In cluster 39 the requests name **2,317,680 objects**. Almost every
  row opens a new group. The answer alone takes 35.36 MiB. Eight
  IkeaHT workers finish in 11.59 ms using 62.94 MiB above the input.
  With the same workers Boost concurrent flat map takes 75.50 ms and
  104.36 MiB. Serial Boost takes 76.53 ms and 100.61 MiB.

![Peak RAM above the input for ten grouping jobs on Ryzen 9700X.
IkeaHT uses less memory in nine of ten jobs with one worker and
eight of ten with eight workers. Median savings are 39% and 38%.
With eight workers Boost uses less for cache cluster 1 and web
visitors, the two inputs with the fewest groups. For 935,538 taxi
route and hour combinations, eight workers need 23.07 mebibytes
with IkeaHT and 50.97 with Boost. Key width matters too. On one
worker, counting 1.15 million cited patents takes 23.58 mebibytes
with IkeaHT, less than the 30.60 needed for 1.12 million Wikipedia
byte patterns. Boost needs about 50 for either column.](figures/columns.svg)

**Peak RAM in MiB above the input, including writing each answer.**
Each row is a different grouping of 2.5 million events. The four cache
rows count requests per object. Web visits are grouped by visitor and
client address. Trips are grouped by pickup zone, drop-off zone and
hour. The other rows count Wikipedia byte patterns, citations per US
patent and interactions per directed pair of Stack Overflow users.
The [input guide](../bench/Inputs.md#ten-count-columns) lists sources,
projections, ranges and packed widths.

All counts start empty, with 64-bit keys and counters and no reservation.
One worker collects every key and count into a single output before
disposal.

| Group by | Groups | IkeaHT 1 | Boost 1 | IkeaHT 8 | Boost 8 |
|---|---:|---:|---:|---:|---:|
| Cache key · 1 | 12,157 | 6.69 | 4.12 | 2.47 | 10.01 |
| Visitor | 56,578 | 18.89 | 5.99 | 4.38 | 6.51 |
| Client address | 103,745 | 17.03 | 6.82 | 3.94 | 6.69 |
| Cache key · 52 | 534,998 | 35.75 | 20.08 | 6.81 | 19.07 |
| Route and hour | 935,538 | 31.81 | 40.32 | 5.80 | 36.89 |
| Eight-byte pattern | 1,118,567 | 32.45 | 38.92 | 7.23 | 37.93 |
| Cited patent | 1,149,174 | 29.23 | 43.54 | 5.68 | 41.00 |
| Cache key · 19 | 1,513,749 | 42.46 | 46.70 | 9.05 | 42.38 |
| User pair | 2,252,112 | 42.89 | 76.67 | 11.22 | 74.52 |
| Cache key · 39 | 2,317,680 | 48.71 | 76.53 | 11.59 | 75.50 |

**Elapsed ms on Ryzen 9700X.** Setup, increments, complete enumeration
and disposal count. The [measurements](../bench/measurements/records.csv)
include CPU time and resident peaks from separate memory replays.
Five placements rotate the starting point in each column. Each column
gets one vote in the median, so four votes come from cache traces.
The job here is to count the IDs. A cache, reporting service or search
engine would do other work as well.

**What does the next operator need?** Even with a single input stream,
workers can [scan their own partitions](Using.md#count-repeat-customers-in-parallel)
once all updates finish. On a [separate eight-worker Ryzen index](../bench/measurements/README.md#alternating-reads-and-updates),
combining eight partial sums took 0.28 ns per row against 0.76 for one
receiver. Separate vectors took 0.80 ns per row against 1.17 for one
vector. Copying the pieces into one contiguous result brought the total
to 1.82 and roughly doubled the output space.

## Scaling across machines

![With space reserved for the full input, IkeaHT builds faster at
every doubling of the worker count on all seven machines. Rates
include setup and settlement. With one, two, four and eight workers,
Ryzen 9700X inserts 142, 196, 327 and 525 million pairs per second.
M4 Pro starts just behind at 136, nearly ties at 194, pulls ahead
at four workers with 356, then ends behind Ryzen at 448. Graviton4
gains the most relative to its own starting rate, rising from 46 to
81, 151 and 262 million pairs per second. Even with that 5.68-fold
gain it finishes at half the Ryzen rate.](figures/construction.svg)

The eight-worker speedup divides each machine's own eight-worker
rate by its one-worker rate. The CPU column divides the corresponding
**total CPU time** for the same task. With perfect linear scaling it
would stay near one.

| Machine | Million rows/s, 1 → 8 | Speedup | CPU time ratio |
|---|---:|---:|---:|
| Ryzen 9700X | 142 → 525 | 3.70× | 2.11× |
| EPYC 9R14 | 57 → 285 | 5.01× | 1.53× |
| EPYC 7R32 | 39 → 141 | 3.58× | 2.16× |
| Xeon 8275CL | 37 → 198 | 5.43× | 1.44× |
| Graviton4 | 46 → 262 | 5.68× | 1.39× |
| M1 Pro | 90 → 252 | 2.82× | 2.49× |
| M4 Pro | 136 → 448 | 3.30× | 2.40× |

Graviton4 scales farther from a slower start. The older Xeon shows a
similar pattern, while M4 Pro is closer to Ryzen. Processor family alone
is a poor guide. The difference between Ryzen and Graviton4 persisted
with GCC 15 at 3.95× and 5.70× respectively.

One worker accesses its storage directly. Extra workers buy parallelism
and add routing, communication and waits for owners. In the eight-worker
build, producers on Ryzen ran out of credit about 5.7 times per 100
boxes, versus 1.3 on Graviton4. In the four-hot-key counter workload
both reached about 18. A count of waits says little about their
duration. The [survey](../bench/Survey.md#reading-the-evidence) records
`blocked`, `boxes` and per-worker times so a run can expose skew.

Even readers that never send a box can [run out of parallel speedup](../bench/measurements/Checks.md#adding-readers).
Doubling frozen readers from four to eight on Ryzen raised throughput
by 91% at 52,127 keys and just 5% at 11.2 million. In the larger case
the team used 90% more CPU time.

## Sharing an index

A [frozen table](Using.md#4-settle-and-freeze-on-one-thread) lets all
readers probe directly. In the lookup recipe each query has an indexed
answer, including misses. The maps are already populated. Each pass
gets a new query block. Here is wall time in ns per query at **95%
hits**, with 2,800,417 keys and values that fit in two bytes.

| Machine | Mutable 1 | Frozen 1 | Mutable 8 | Frozen 8 | Boost flat 8 | Boost bulk `cvisit` 8 |
|---|---:|---:|---:|---:|---:|---:|
| Ryzen 9700X | 5.50 | 5.48 | 1.68 | 1.31 | 2.49 | 2.70 |
| Graviton4 | 21.19 | 21.12 | 2.60 | 2.41 | 2.53 | 8.52 |
| M4 Pro | 5.33 | 5.31 | 1.28 | 0.85 | 1.20 | 4.45 |

The one-worker paths are nearly tied here. With eight workers, freezing
removes the trip to each key's owner. At 5% hits the eight-reader
Graviton4 times were 1.44 for frozen and 1.43 for Boost flat. With
only 52,127 keys and 95% hits the gap widened to **1.43 versus 0.80**.
Fewer bytes per key help less when the original index fits in cache.

Freezing changes the way work is scheduled too. One frozen reader
can finish without waiting for any other. Mutable workers have to
serve each other, even those with no input left. When writes must
interleave with reads, keep the mutable team.

For an index that changes between reports, budget for draining the
writers and settling growth. On an **already settled** index of
1,889,653 records, here is what it cost to freeze, retire transport
and return to writing with the same eight owners.

| Machine | Mutable → frozen ns/query | Switch, µs | Queries to recover the cost |
|---|---:|---:|---:|
| Ryzen 9700X | 1.25 → 0.92 | 14.8 | 46k |
| Graviton4 | 2.16 → 1.96 | 22.3 | 107k |
| M4 Pro | 1.28 → 0.69 | 13.5 | 23k |

The last column estimates a crossover from [nine read phases](../bench/measurements/README.md#alternating-reads-and-updates).
Each reads every key in reverse insertion order, mutable first.
Divide the switch time by the saving per lookup in each phase, then
take the median.

For a short report, time the [whole cycle](../bench/measurements/Checks.md#between-two-updates).
On Ryzen, 8,192 updates followed by 8,192 reads took 26 µs with a
freeze and return to writing, against 22 µs staying mutable. At 49,152
reads the order of the trials mattered. Freezing won 11 of 20 pairs.
At 262,144 reads it won all 20, taking 208 µs against 289 µs at the
median. Outstanding growth adds a [settlement cost](#time-away-from-the-application)
before freezing.

## Individual calls and spans

A filter can [submit each qualifying row](Using.md#price-unrelated-requests)
immediately. It needn't wait for the answer or build a temporary column.
When keys already sit together, a span usually costs less to submit.

| Ryzen · index and hit rate | IkeaHT 1 | Boost 1 | IkeaHT 8 | Boost 8 |
|---|---:|---:|---:|---:|
| 52,127 · 5% | 2.41 / 1.86 | 3.63 / 3.73 | 0.33 / 0.26 | 0.56 / 0.52 |
| 52,127 · 95% | 3.44 / 3.00 | 3.32 / 3.21 | 0.49 / 0.43 | 0.45 / 0.45 |
| 2,800,417 · 5% | 4.77 / 4.24 | 7.69 / 7.66 | 0.80 / 0.73 | 1.09 / 1.09 |
| 2,800,417 · 95% | 6.00 / 5.58 | 14.92 / 14.90 | 1.29 / 1.30 | 2.50 / 2.51 |

Each pair shows **individual / 2,048 at a time** in elapsed ns per
query. For each of [860,117 queries](../bench/measurements/queued.csv)
the output includes a result even on a miss. Frozen IkeaHT gets the
same keys, 256-probe waves and end of stream in both cases. Boost
flat map uses `find` for each key in either input shape. The spans
are already available. These times give the room for a gathering step
to pay for itself. For the larger index with eight readers and 95% hits
there is practically none.

The cost of individual calls varies by machine. On [21 matching
single-worker streams](../bench/measurements/Checks.md#keys-as-they-arrive),
queued calls delivered **83% of span throughput on Ryzen, 82% on
Graviton4 and 54% on M4 Pro**. Each stream has one completion at the end.
These cases were selected to explore changes with hit rate.

### When the next key depends on the answer

Following a link forces a wait before the next hop. A wide frontier
lets the application advance many paths per completion. Here is the
cost in **ns per hop** for [2,097,152 links](../bench/measurements/Checks.md#following-links)
on one Ryzen worker, including a new handle, binding and completion
at every level.

| Independent paths | 1 | 16 | 32 | 64 | 256 |
|---|---:|---:|---:|---:|---:|
| IkeaHT | 107.58 | 16.28 | 9.96 | 6.39 | 4.72 |
| Boost flat | 59.47 | 12.34 | 12.33 | 12.26 | 12.17 |

With the same keys available up front, queuing them individually
on one handle took **5.71 ns** per lookup. Forcing completion
after each known key took **108.09 ns**. The crossover also depends
on the working set. At 65,536 links Boost led at every width tested.

## How many passes will use the index?

The first column pair pays for building the index and running one pass.
The second spreads that build over six passes. The third times just the
steady work. Each pair shows **IkeaHT / Boost** in elapsed ns per original
input. The worker budget is eight. Each column selects the fastest fixed
Boost option for that amount of reuse.

| Machine and input | Build + 1 | Build + 6 | Warm |
|---|---:|---:|---:|
| Ryzen · join, 7% selected | 0.97 / 3.15 | 0.25 / 0.64 | 0.10 / 0.12 |
| Graviton4 · join, all rows | 3.19 / 3.42 | 1.84 / 1.63 | 1.57 / 1.26 |
| Ryzen · held-out text | 6.05 / 28.46 | 1.53 / 5.62 | 0.60 / 1.01 |
| Graviton4 · held-out text | 12.05 / 39.68 | 3.40 / 7.90 | 1.67 / 1.45 |
| M4 Pro · held-out text | 6.82 / 14.91 | 1.84 / 3.21 | 0.75 / 0.81 |
| M4 Pro · BFS, three levels | 27.84 / 17.45 | 13.03 / 9.14 | 9.85 / 7.45 |

* **Join.** A predicate selects events to look up in a customer map.
  The clock includes filtering and aggregation. The unit is an input
  row even when only 7% need a lookup. On Ryzen, [running the maps
  in separate processes](../bench/measurements/Checks.md#run-order)
  reduced the six-pass speedup for that case from 2.50× to 1.80×
  in a repeat with a fresh build.
* **Match passages.** Build a dictionary of overlapping 12-byte
  sequences from Shakespeare. Each match unique to one source record
  votes for it. The held-out book is *Moby-Dick*. Encoding and
  voting count toward time per 12-gram. On Graviton4 the six-pass
  result uses 25.84 CPU ns per gram with IkeaHT and 17.89 with Boost,
  despite the shorter elapsed time.
* **Breadth-first search.** The map translates sparse vertex IDs to
  rows as each frontier expands. A bitmap tracks visits. The
  [tutorial](Using.md#discover-a-breadth-first-frontier) uses a
  mutable set for discovery.
  The unit here is an edge visited. Boost led on all three machines in
  the plotted runs. The short traversal was [sensitive to run order](../bench/measurements/Checks.md#run-order).

For another reuse count, start with `index_build_ns` from the
[operator results](../bench/Operators.md), add the query cost of each
pass and divide by the total inputs. The first pass can see a different
cache state. A time per input below 1 ns reflects aggregate parallel
throughput.

## Single-worker streams

The optional [four-map comparison](../bench/Slice.md#comparing-abseil-and-f14)
uses streams of 290,129–2,031,031 distinct table keys on Ryzen. A
caller sees up to 2,048 inputs at a time. Abseil and F14 each get two
callers, the ordinary one and one using the map's own prefetch interface.
F14 also reuses its precomputed token. The table shows both times
in that order. None of these runs needs concurrent mutation.

| Clang 21, ns per input | IkeaHT | Boost flat | Abseil flat | F14FastMap |
|---|---:|---:|---:|---:|
| Read | 3.13 | 4.59 | 7.21 / 7.17 | 7.78 / 6.03 |
| Increment existing counter | 3.34 | 5.33 | 5.93 / 5.26 | 5.51 / 4.78 |
| Insert or replace | 5.25 | 7.20 | 12.10 / 9.96 | 9.72 / 6.64 |
| Updates and reads | 3.67 | 5.07 | 7.21 / 7.01 | 7.45 / 6.08 |
| Requested MiB | 9.9 | 24.3 | 22.4 | 24.3 |

These maps start with primed storage. Assignments touch each key
once, after removing the ones to be reinserted. The five walks vary
size, key distribution and effective value width together with the
membership rate. To isolate a hit-rate crossover, the
[adaptive recipe](../bench/Reproduce.md#test-a-conclusion-on-new-inputs)
varies membership within a walk and also compares queued individual
requests with spans. Neither form waits for each answer. An application
that needs one answer to form the next key has less independent work.

## Room to grow

A job can have room for the finished index and still run out of RAM
while filling it. At a resize, an ordinary flat map can need the old
and new arrays in memory together. On Linux, IkeaHT reserves address
space for the next arrays, touches pages as entries arrive and [releases
old pages](Architecture.md#regions-and-ownership) as soon as the
migration frontier passes them.

In the [growth figure](../README.md#growing-from-empty), one Ryzen
worker builds from 2,097,152 distinct, shuffled 64-bit keys with
full-width values. Without a size hint IkeaHT finishes at **45.92 MiB**
and peaks at **46.36 MiB**. Boost finishes at **64.54 MiB** and
peaks at **96.32 MiB**. That is **0.44 MiB versus 31.78 MiB** above
the respective endpoints.

The peaks in Boost’s memory use line up with long pauses. Boost holds
both arrays during a rehash, and the caller waits for the move. IkeaHT
spreads the move across many turns. The lines show **resident memory** above
the prepared input at each sample. A stem reaches a new Linux high-water
mark since the preceding sample. Its width says nothing about duration.
The [memory replay](../bench/Reproduce.md#growth-and-memory) takes the
median at each position across five builds. Requested bytes can count
untouched or discarded ranges in IkeaHT and miss the overlap during a
single Boost insertion.

How much headroom is useful depends on the estimate available to the
builder. The [capacity comparison](../bench/measurements/capacity.csv)
crosses eight sizes from 52,127 to 2,800,417 entries with two key
ranges and two payload widths. Each cell has the same inputs, hint
and worker count in both maps.

| Ryzen build | Lower IkeaHT peak | Median saving at peak | Median saving at finish |
|---|---:|---:|---:|
| 1 worker · no hint | 32 of 32 | 55% | 36% |
| 8 workers · no hint | 25 of 32 | 48% | 31% |
| 1 worker · full hint | 32 of 32 | 37% | 37% |
| 8 workers · full hint | 24 of 32 | 29% | 29% |

Each saving compares two medians over five placements. Each setting
counts once. With an accurate reservation both maps usually avoid a
resize. At small sizes [each additional writer](#space-for-a-live-index)
can cost more memory than packing saves.

### Load and resident bytes per entry

![As one Ryzen worker inserts 64-bit keys and values without a size
hint, load climbs between resizes and falls each time capacity grows.
Near 1.7 million keys, IkeaHT increases capacity by 50%. Load drops
from 81.25% to 54.3%. Resident bytes per entry barely change at first,
from 19.13 to 19.42, then rise gradually to 26.22 as entries move.
Boost roughly doubles capacity. Its load falls from 87.3% to 43.8%
and resident bytes per entry jump from 19.88 to 39.34 in one sampling
interval. As the new slots fill, both costs fall. At 2,097,152 keys
IkeaHT is 66.7% full at 22.96 bytes per entry. Boost is 53.3% full at
32.27 bytes per entry.](figures/residency.svg)

**Same stream as the growth figure.** The top curve divides live
entries by destination slots, including during incremental migration.
The bottom divides resident bytes above the input by live entries.
These samples fall between calls. A taller sawtooth means the size
at which the application stops matters more. The [paired replay](../bench/measurements/trajectory.csv)
also records capacity and entries still in the source generation.

## Time away from the application

A scheduler cares when its thread can run something else. A request
cares when its answer arrives. IkeaHT can hand control back with
requests still queued. Measuring that handoff answers the first
question. It says little about the second.

Consider [the same unreserved build](../README.md#growing-from-empty).
The application hands over 64 rows at a time. Boost performs 64 native
assignments. IkeaHT accepts the span, doing some execution and
migration along the way. Each map takes about **60 ms** to build
in a separate run without per-call timers. The difference is how much
time each can take **in a single turn**.

| Rows per turn | Turns per map | IkeaHT median / worst | Boost median / worst | Over 200 µs, IkeaHT / Boost |
|---|---:|---:|---:|---:|
| 1 | 31,457,280 | 79 / 108 µs | 18.51 / 18.71 ms | 0 / 105 |
| 64 | 491,520 | 80 / 98 µs | 18.45 / 18.64 ms | 0 / 105 |
| 256 | 122,880 | 80 / 95 µs | 18.45 / 18.61 ms | 0 / 105 |

**Median and worst of 15 build maxima** for each map and row count.
Each of five inputs and placements had three trials. At 64 rows the median longest turn was about
**232 times as long for Boost**. The [repeat from a clean build](../bench/measurements/pauses-repeat.csv)
gave 81 µs versus 18.40 ms and worst turns of 159 µs versus 18.72 ms.
The 64-row trials ended with no migration steps left.
[Per-stage counts and times](../bench/measurements/pauses.csv) include
close, progress and remaining maintenance separately.

The separate [growth survey](../bench/measurements/README.md#parallel-service)
timed 8,513 calls to `maintain` and 125,265 calls to `progress` on
Ryzen. The longest took **94 µs and 54 µs** respectively. A submission
can also do work inline. Of 237,702 submissions, 348 took over 200 µs.
All but one started within that writer’s first 65,536 rows.

Three details matter for scheduling.

* **First touch.** With full reservation the same 64-row comparison
  took 9.58 vs 20.01 ns per input, but the median longest turn was
  359 µs for IkeaHT and 99 µs for Boost. All 94 IkeaHT turns over
  200 µs came in the first 65,536 inputs. A large reservation can
  touch hundreds of new pages while processing the first wave.
* **Where the input ends.** Stopping 256 rows past a size change,
  at 1,704,192 rows, left a median [11.35 ms of work](../bench/measurements/settlement.csv)
  to settle the table. The application could spread it out. The median
  was 2,116 maintenance calls. The longest of 31,734 calls took 58 µs.
  A loop that runs them all at once before freezing pays the whole sum.
* **Peer service.** With eight writers a submission can wait for
  credit while serving other owners. Across [59,448 turns per map](../bench/measurements/growth.csv)
  with a quarter reservation, Ryzen's longest took 0.60 ms for IkeaHT
  and 20.35 ms for Boost concurrent flat map. With full reservation
  the maxima were 1.91 and 2.58 ms. [Other machines and builds](../bench/measurements/README.md#parallel-service)
  saw longer stalls. An [owner that gets scheduled late](../bench/measurements/Checks.md#waiting-for-an-owner)
  can delay other writers. There is no hard pause bound.

## Space for a live index

Reader count and writer count are independent. If a small index
will serve eight readers, building it with one or two workers can
save more memory than changing how it is queried.

For example, consider **52,127 wide keys and two-byte codes**.
Each writer needs at least one region of 32,768 slots. Two regions
fit the keys at 79.5% load. Eight regions are just 19.9% full.
Each extra region needs 64 KiB of control data and 224 KiB of slots.
Freezing retires the transport and keeps that layout.

| Writers before freezing | Readers | Slots | Live index |
|---|---:|---:|---:|
| 1 or 2 | 8 | 65,536 | 629 KiB |
| 4 | 8 | 131,072 | 1,189 KiB |
| 8 | 8 | 262,144 | 2,342 KiB |
| Boost flat | 8 | 61,439 | 1,024 KiB |

With [two writers](../bench/measurements/readers.csv) the frozen index
requests **39% less** than the flat map. The small-index points in
the figure below use as many writers as readers. On the larger index
of 2.8 million keys, eight readers use 36.15 MiB against 64.00 MiB.

![Requested space for eight kinds of live index on Ryzen 9700X.
Increasing the team from one to eight barely changes the large
lookup index. For 2.8 million keys IkeaHT grows from 36.12 to
36.15 mebibytes while Boost stays at 64. With eight workers,
grouping takes 3.86 mebibytes for IkeaHT versus 8.26 for Boost.
The join index takes 3.41 versus 8, and the passage index takes
12.74 versus 27.86. Boost uses less space in two cases with eight
workers. For 52,127 keys IkeaHT rises from 0.58 to 2.29 mebibytes
while Boost stays at 1. For graph traversal IkeaHT rises from
3.11 to 4.54 while Boost stays at 4.26.](figures/memory.svg)

**Live allocations in MiB at equal worker counts** on the
[throughput jobs](#throughput-by-workload). Each setting contributes
once. The median saving is 44% with one worker and 44% with eight,
with the smaller footprint in 15 and 11 of the 15 settings respectively.
Giving each of the eight index shapes equal weight instead yields
48% and 46%. The [measurement notes](../bench/measurements/README.md#live-index-space)
give the grouping and exact denominators.

IkeaHT’s count includes worker state and active or retiring transport.
Boost uses flat storage on one worker and for shared reads, concurrent
storage for parallel writes. The graph includes edges and offsets on
both sides. These are requests to the allocator. [Budget separately](Reference.md#budgeting-memory)
for input, output, handles, stacks, allocator overhead and growth.

## When a key loses a byte

A 64-bit interface can carry small IDs and counts. IkeaHT can take
advantage of their range without changing the types. For example, in
the [citation column](../bench/Inputs.md#ten-count-columns) every cited
patent ID fits in 23 bits and no patent receives more than 94 citations.
The bucket and fingerprint identify each front-yard key exactly.
Only the one-byte count remains in its slot.

| One-worker count | Front suffix + counter | IkeaHT bytes/group | Boost bytes/group |
|---|---:|---:|---:|
| Cited patent | 0 + 1 | 4.21 | 29.20 |
| Client address | 1 + 1 | 5.74 | 20.22 |
| Taxi route and hour | 2 + 1 | 8.43 | 35.87 |
| Cache object, cluster 39 | 5 + 1 | 10.98 | 28.96 |

These are [live table bytes](../bench/measurements/records.csv) per
distinct key just before disposal, with spare capacity, control data,
worker state and overflow. The output itself adds 16 bytes per group
to either job.

**Growing the address.** At 1,024 regular buckets, 10 address bits and
14 fingerprint bits already encode three bytes. At 262,144 regular
buckets they can encode four. In between, half steps, overlapping
bits and rounding to whole bytes let the same suffix width serve
many sizes. The [growth replay](../README.md#growing-from-empty)
ends at 98,304 buckets. It never reaches the next byte boundary.

In a [longer replay](../bench/measurements/README.md#packing)
the change comes just after 5,111,808 live rows. At the same 75% load
on either side, the 64-bit map goes from 196,608 to 262,144 buckets
and drops from five suffix bytes to four. It uses fewer bytes per
front slot, **15 down to 14** including control and an eight-byte
value. Total resident memory still rises from 91.83 to 114.86 MiB.

**The starting size also matters.** Here are resident MiB above the
input at 6,291,456 live keys. Both unreserved maps and maps reserved
for this many keys have finished migrating. The two middle rows use
identical 32-bit pairs. Only the C++ types change.

| Data and interface | IkeaHT grown | Boost grown | IkeaHT reserved | Boost reserved |
|---|---:|---:|---:|---:|
| 64-bit pairs | 114.86 | 128.50 | 113.56 | 128.38 |
| 32-bit pairs in 64-bit types | 58.89 | 128.55 | 49.62 | 128.38 |
| 32-bit pairs in 32-bit types | 58.89 | 68.54 | 49.63 | 68.43 |
| 32-bit set | 26.90 | 38.56 | 17.62 | 38.44 |

Starting at the larger size leaves **no suffix** for these 32-bit keys.
Starting small carries a rounded width through earlier growth steps.
The same records still have a one-byte suffix, costing 8 MiB over
8,388,608 slots. A larger address makes the saving possible. The
[packing decision](Architecture.md#paying-for-a-key-once) determines
whether the table realizes it.

**A temporary spike can have a lasting cost.** In a [replay of the
patent counts](../bench/measurements/Checks.md#the-same-counts-in-a-different-order),
one exceptionally wide count left the front slots unchanged. Widening
one count in sixteen took the front value field from one byte to five.
Restoring every count left 10.62 MiB of table storage against 4.62 MiB
in the original index. Settlement finishes migration. It does not
automatically narrow fields.

## Reading the measurements

For the seven jobs in the throughput comparison, each setting uses
the geometric mean of five confirmation walks, paired by input.
Within a walk we take the median of timed repetitions for builds,
grouping, updates and lookups. The read operators with index construction
charge the actual build and six passes. Each walk changes the public
placement seed. Boost uses its own native placement.

For instance, on Ryzen, eight-worker grouping ran at **4.07×** the
throughput of the fastest Boost option, the single-worker flat map.
Across the five inputs the ratio ranged from 3.68× to 4.47×. Those are
observed extremes. The [operator CSV](../bench/results.csv) gives
a different comparison for `low_vs_boost` and `high_vs_boost`. They
always use `boost` at the **same worker count**. For additional columns,
memory replays and service runs, see the [measurement index](../bench/measurements/README.md).

Elapsed time includes submitting work, service and result delivery.
CPU time sums worker costs. The main clocks exclude input generation,
file I/O, launching the steady workers and checking answers. Where
the index is built separately for a read operator, its setup includes
launching the construction workers. [Operator timings](../bench/Operators.md)
specify construction, conversion and disposal for each job.

The main Linux comparisons use Clang 21 and libstdc++ at `-O3` with
Boost 1.90.0. Ryzen uses `-march=native`. The EPYC 7R32, Xeon, EPYC
9R14 and Graviton4 guests use x86-64-v3, x86-64-v4, znver4 and
Neoverse V2 targets respectively, with static links and distinct
cores as reported by each guest. The GCC comparisons use GCC 15.
The Apple runs use Zig 0.15.2 C++ with libc++ at `-O3` for the
corresponding M1 or M4. macOS controls placement. The M1 Pro laptop
was in use during measurement.

[Check the setup](../bench/README.md#one-short-comparison),
[repeat one comparison](../bench/Reproduce.md) or
[try a column of your own IDs](../bench/README.md#try-a-different-workload).
