# End-to-end workloads

A worker count is the total number of software threads driving the job. A
walk fixes the input and public seed across crossed settings. Split a
fixed amount of work into contiguous ranges. Each worker sends queries,
executes owner work and delivers results. IkeaHT and
Boost use the same logical CPUs. We charge the full service interval
from the earliest worker start to the last result, excluding thread
startup. Also record launch-to-join time, summed worker CPU and, where
requested on Linux, hardware counts.

## Running the jobs

Use the [standalone suite](Survey.md#compare-implementations) and run
from the root. These examples use up to eight logical CPUs. Set
`workers=1,2` on smaller machines.

```sh
make -j4 benchmark
python3 tools/survey.py passages job=text --cross workers,source --walks 1
python3 tools/survey.py amounts job=join --cross workers,select --walks 1
python3 tools/survey.py counts job=group labels=original,mixed order=recorded,shuffle \
  --cross workers,labels --walks 1
```

These use deterministic smoke inputs. For file-backed cells, add a
named dataset, for example `dataset=book --data book=train.txt,test.txt`.
For grouping pass one file of unsigned little-endian 64-bit IDs, such
as `dataset=events --data events=ids.u64`. The chosen files must cover
the requested whole records or rows. A seeded start can wrap once.
The runner records a file's hash the first time a walk uses it. A
rotation that skips a dataset remembers its paths and any recorded
hashes without reading the files. If the dataset returns, the hashes
must still match. To relocate files on replay, pass the same names
with `--data`. A summary with `--report` only needs the raw capture.
File I/O, fixture creation and independent reference generation are
outside the timed interval.

`ikeaht` uses mutable owner execution through the public API.
`frozen` uses the same API after an explicit transition to direct reads.
Each index gets its own allocation. On a
team the three read operators also test the following native Boost
choices on identical inputs.

| Strategy | Build | Probe |
| --- | --- | --- |
| `boost` | Serial flat map | Shared read-only `find` |
| `boost_cvisit` | Parallel concurrent flat map | Scalar `cvisit` on individuals or range `cvisit` on spans |
| `boost_move` | Parallel concurrent flat map moved into a flat map | Shared read-only `find` |

For `boost_move` the workers finish before the move. The native
constructor and disposal of the moved-from object are timed. For read-only operators
build from the same nonzero-valued, shuffled dictionary. Charge
construction separately as one observation per index and cell, including
reservation and construction workers. `first_with_build_ns` charges
the build plus the first pass. `phase_with_build_ns` spreads the same
build over every pass, including the first. Both are divided by the total number
of original inputs in each case. To price a different amount of reuse,
add `index_build_ns` once to the expected query time.
`ns` omits the first pass, which is always recorded in `first_ns`.
`allocated` counts requested map or index storage, excluding common
input/output columns, worker stacks and allocator overhead.

The mutable and frozen IkeaHT comparisons use the same 4,096-row
construction spans, regardless of query window. Each index receives its own
private overflow randomness. The final owner drain, handoff
and subsequent retirement are included in construction. These
components are also reported separately. `setup_cpu_ns` records process
CPU for construction, including all workers.

For read operations, raw CSV rows also record producer reductions.
`avoided` counts original reads saved by grouping. A fallback for
lack of reply space contributes zero. `observations` counts
inactive waves examined for repetition. `reconstruction_bytes` is
the size of the reply pools, included in `buffer_bytes`.
Uninstrumented controls leave the fields blank. Use
`--metrics raw.avoided/requests,raw.observations,raw.reconstruction_bytes`
with the [decision reader](Decision.md). On a join divide by
`selected` for the fraction of issued reads avoided or by `requests`
for the fraction of all input rows.

## Which passage did this come from?

[Encode](grams.hpp) each 12-byte window as a 60-bit key.
ASCII letters ignore case. Space, period, comma, apostrophe and hyphen
are separate symbols. Every other byte, including each digit, is
symbol 31. Never span a record boundary. A gram identifying several
training records counts as a lookup hit but casts no vote. A unique
top document needs at least `support` percent of all grams in the
passage. `assigned` counts reported identities. `identified` counts
correct known excerpts. A held-out passage can contain real shared
text. A separate sorted index checks every lookup, with an ordered
map checking each vote. Noise replaces a percentage of bytes by
question marks. `normalize=during` charges the rolling encoding, column
write, lookup, projection and voting. `before` reuses encoded input.

The [driver](identification.hpp) verifies each lookup and each
classification. Bulk visitation has to put matches in their original
positions and fill misses. That work is timed. All costs use the number
of query grams as the input count.

## Foreign-key join

The first file contains interleaved unsigned little-endian 64-bit
primary keys and nonzero values without a header. The second contains
one such foreign key per row. Duplicate primary keys are invalid.
Apply a prepared predicate with `select` percent acceptance, then
return the hit count and modular sum. Selection travels with the row
during shuffling or stable sorting. `labels=mixed` permutes keys before
reordering. A binary search checks the outcome per worker.

[The operator](join.hpp) consumes the deferred callbacks
directly. Window one issues individual selected requests. Larger
windows pay to gather selected keys, or submit the original span at
100% selection. Span callers share one compiled gather
function. The call costs one invocation per filtered window. Check
linked placement across binaries on selective joins. The predicate
loop alone can move whole-operator time even with an unchanged map.
Flat map callers select and aggregate directly.

Include initialization and settlement in setup, then measure the
same workers probing the indexes. Range visitation can accumulate
hits directly because a miss adds zero to both totals. This caller
pays for selection and gathering on the same boundaries as IkeaHT.
Individual submission uses scalar `cvisit`. Check the `boost_api` and
`phase_with_build_ns` fields alongside the steady rates.

### Filtering events as they arrive

Cross `submission` to hold rows, predicate, placement, probe width,
aggregation and completion boundaries fixed. Each IkeaHT worker closes one
handle after its final selected event. This example uses a caller
buffer as large as one probe wave.

```sh
python3 tools/survey.py events job=join workers=1 window=256 probes=256 \
  submission=queued,buffered,prepared --cross submission --walks 5 \
  select=1,5,10,20,35,50,65,80,95,100 --follow select --points 5 \
  --arms ikeaht,frozen,boost --samples 6 --focus ikeaht --seed 881405
python3 tools/decision.py events --vary submission --base queued --by select
```

| Submission | What is timed |
|---|---|
| `window` (default) | Selection within successive input windows as described above |
| `queued` | Apply the predicate and submit each selected key immediately. The caller needs no buffer and ignores `window`. |
| `buffered` | Allocate a buffer, gather across input windows, submit spans of `window` accepted keys and the remaining tail, then release the buffer |
| `prepared` | Consume a preselected column in spans of up to `window` keys. All participants skip selection. |

Scalar indexes apply the predicate directly on both `queued` and
`buffered` cells. They need no caller buffer. Use their variation to
check drift. The `prepared` control excludes work, so use it only to
estimate headroom. Times use all original rows as the denominator.
Check `selected`, the trace, the hit count and the sum across callers.
Divide by the realized selection fraction to obtain cost per lookup.

## One global histogram

[Group](grouping.hpp) the **same stream** at each worker count.
Time an empty table through all updates, enumeration into result buffers
and teardown. A capacity hint is a percentage of input length. No arm
receives the true cardinality. The map can be discarded after the
scan, so do not bill it for draining maintenance on a retained table.
After timing, verify every output row against an independently sorted
copy of the input. No caller pre-aggregates keys.

At one worker use Boost flat subscript. With several, use one
concurrent flat map and `try_emplace_or_visit`. A bulk visit alone
would omit first occurrences. One worker enumerates the result of
each map while any other required owners keep serving. `scan_ns` is
that worker's enumeration interval in ns/event. `release_ns` is
disposal on the coordinating thread in the same units. Both are
included in wall time.

## Traversing external vertex IDs

[Traversal](traversal.hpp) starts from a row in an adjacency
list. Edges name their targets with 64-bit identifiers. Look them up
to get dense row numbers. Claim first discovery through a shared bitmap
and form the next frontier from the successful claims. Every table receives the same
shuffled key-to-row dictionary and the same external target IDs.
Every edge names a known row. A bulk Boost visitor can append rows
directly without reconstructing missing positions, since a level
can discover vertices in any order. Check that the visit count equals
the number of probes. Dense row numbers derived during fixture
preparation are used only for the reference traversal.

Use `root=hub` for the first vertex of maximum out-degree or
`root=sample` for the source of a seeded edge. `hops=0` means the
entire reachable component. `labels=mixed` reversibly permutes the
names. Keep all workers alive across levels. Divide a frontier by
vertex count and synchronize after each expansion, including workers
with no local probes. New discovery order can change with scheduling.
The trace is for the serial reference. Every rotation must reproduce
all distances, including unreachable vertices, the number of levels and
the number of probes. `ns` is per examined edge. `allocated` includes
edge targets, row offsets and the retained index. `scratch_bytes`
counts bitmap, distances, frontier and query vectors separately. The
clock includes clearing the bitmap and distances and forming each
frontier. It excludes preparing input files and validation.

```sh
python3 tools/survey.py graph job=bfs --cross workers,root,hops \
  workers=1,8 root=hub,sample hops=4,0 labels=mixed --walks 1
```

For file-backed cases pass two equal-length columns of little-endian
unsigned 64-bit endpoints in edge order.
