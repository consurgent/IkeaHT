# What the tables store

[Throughput and space](#seven-operators) · [Counts from source data](#ten-count-columns) ·
[Prepare a column](#prepare-a-column) · [Growth and lookup controls](#controlled-streams)

A workload name describes the job the **map** does. Counting the frequency
of cache keys and implementing a cache are different jobs, even on the
same requests. These comparisons time the former. They give no estimate
of the speedup of an entire service.

## Seven operators

The throughput figure and its matching space summary use all 15 settings
below. Six operators use generated data. The seventh uses published text
to construct an identification problem. None replays a deployed application.
Every map accepts unsigned 64-bit keys and values. The last column gives
IkeaHT's observed **key suffix + value bytes per front slot** on the
[matching Ryzen inputs](Reproduce.md#repeat-a-comparison), with one and
eight workers. A zero-byte suffix means placement and the fingerprint
hold the whole key. Each slot also has two control bytes. Spare slots,
exceptions stored in regional back yards and worker storage all count
towards the measured footprint.

| Job | Key → value | Settings | Packed bytes |
|---|---|---|---|
| Build | Distinct ID → payload | Reserve for ¼ or all of the input | 0–5 + 2 or 8 |
| Group | Customer ID → event count | Build from empty, emit all groups | 5 + 1 |
| Count | Existing ID → running counter | Uniform or 30% directed at four keys | 5 + 5 |
| Read | ID → nonzero code | 52,127 or 2,800,417 keys × 5% or 95% hits | 5 + 2 |
| Join | Customer ID → amount | Admit 7% or all of the events | 5 + 2 |
| Breadth-first search | External vertex ID → adjacency row plus one | Traverse three levels or the whole component | 5 + 2 |
| Match passages | Normalized 12-gram → document code | Excerpts or a different book | 4 + 2 |

**Building an index.** Each [build](construction.hpp) writes 290,129
to 2,031,031 distinct IDs in shuffled order. Some IDs are small integers
with gaps, others span 64 bits. Values use up to 16 or 64 bits. Both
reservation levels use the same pairs. Setup through final maintenance
is timed. The index is kept for use.

**Grouping events.** The [fixture generator](../tools/evaluate.py)
draws 1,048,576 uniform 18-bit IDs with Python seed `971411`. Each walk
takes 683,299–913,513 consecutive events from a circular offset and
permutes the IDs reversibly. These are synthetic customer IDs. The
[grouping operator](grouping.hpp) reserves for 32% of rows, counts
every event, collects all 242,837–254,128 groups into one output and
disposes of the table. Sorting to verify the counts happens afterwards.

**Updating existing counters.** Start with 290,129–2,031,031 wide IDs
and counters initialized with up to 40 significant bits. Each pass makes
1,301,491 increments with replacement. The hot stream directs 30% of
draws to four keys and draws the rest from the full set. Repeated passes
update the same counters. There is no insertion or enumeration on this
clock.

**Probing an existing index.** Each pass makes 860,117 queries, each
with one indexed output, including a zero on a miss. IDs span 64 bits
and codes use up to 16. The absent pool has as many members as the live
pool. Both reads and counts reserve the full population and populate
the map before timing. The [caller](ownership.cpp) draws fresh query
blocks for each read rotation and repeats the count stream unchanged.

**Looking up amounts.** A [join](join.hpp) uses the same generated
event pool as grouping, with its own offset and label permutation. It
looks up 229,376 primary keys whose amounts are `1 + ID % 1097` before
permutation. About seven eighths of selected keys match. A prepared
predicate filters rows. The caller collects a match count and a sum.
Cost is per input row, including those filtered out.

**Traversing a graph.** The [BFS driver](traversal.hpp) generates
65,537 vertices linked in a ring with additional directed edges. Starting
at the hub visits 20,504 edges in three levels or all 262,901 edges.
Each edge names a vertex by a sparse external ID. A lookup translates
that ID to a row. A separate bitmap claims newly reached vertices.
Time includes frontier handling and the distance calculation. The
[tutorial program](../examples/frontier.cpp) demonstrates a different job,
using a mutable table to record discovery itself.

**Matching passages.** The [text driver](identification.hpp) takes
933, 1,411 or 1,997 complete 1,024-byte records from Project Gutenberg's
[Shakespeare](https://www.gutenberg.org/ebooks/100). It [encodes](grams.hpp)
each overlapping 12-byte window in 60 bits. Letter case folds, space and
four punctuation marks retain distinct codes, and all other bytes share
a sentinel. The fixture collapses repeated grams before building the map.
Of 800,500–1,676,475 distinct grams per index, those unique to one record
name that record. Each such match casts one vote for its source. A
shared gram has code one and [casts no vote](Operators.md#which-passage-did-this-come-from).

Each pass identifies 397 or 513 passages from that index or from
[Moby-Dick](https://www.gutenberg.org/ebooks/2701). The generator replaces
0% or 3% of query bytes with question marks. About 72–100% of grams match
for excerpts and 3–8% for the other book. The clock includes encoding the
queries, looking up each gram and voting. Each pass has 402,161 or
519,669 query grams. The experiment uses actual prose and constructed
query passages.

**Reuse and weighting.** The join, graph and text jobs reserve for
the exact dictionary size. Charge one build and six uses, including
the first. Dictionary preparation, such as extracting the distinct
training grams, precedes the clock for both libraries. Build, group
and count use the median of six timed runs, read the median of four,
after one initial run. Each setting combines five walks by geometric
mean. Each walk weighs the same regardless of row count. The space
summary takes the median saving across settings. Some pairs of
settings use the same table with different queries. For timings,
native calls and checks see [Operators](Operators.md) and
[Survey](Survey.md#what-boost-does). The [recipes](Reproduce.md)
specify each draw.

## Ten count columns

This separate comparison fixes the operator and changes the data.
Take the first 2,500,000 projected keys in each source, rotate the
starting row, increment one counter per row and return every key and
count. For example, the patent result gives the number of citations
received by each patent **in these edges**. It keeps the heavy keys
and locality of this part of the file. It cannot characterize all
citations in the collection.

All ten maps are `uint64_t → uint64_t`, initially empty, with no size
hint. **Key bits** is the bit length of the largest projected ID.
**Most** counts rows for the most frequent ID. Packed sizes below
describe the front at output, across both worker counts. An exceptional
count can live in the back yard even with one-byte values in the front.

| Column | One group per | Groups | Key bits | Most | Packed bytes |
|---|---|---:|---:|---:|---|
| `cluster1` | Cache object, cluster 1 | 12,157 | 64 | 19,440 | 5 + 2 |
| `user` | Anonymized visitor | 56,578 | 64 | 7,854 | 5 + 1 |
| `address` | Client address | 103,745 | 32 | 5,324 | 1 + 1 |
| `cluster52` | Cache object, cluster 52 | 534,998 | 64 | 17,084 | 5 + 1 |
| `taxi` | Pickup zone, drop-off zone and hour | 935,538 | 34 | 93 | 1–2 + 1 |
| `wiki` | Eight consecutive bytes | 1,118,567 | 64 | 2,926 | 5 + 1 |
| `patent` | Cited US patent | 1,149,174 | 23 | 94 | 0 + 1 |
| `cluster19` | Cache object, cluster 19 | 1,513,749 | 64 | 206 | 5 + 1 |
| `pair` | Ordered pair of interacting users | 2,252,112 | 46 | 91 | 2–3 + 1 |
| `cluster39` | Cache object, cluster 39 | 2,317,680 | 64 | 2 | 5 + 1 |

### Where the keys came from

* **Recorded cache requests.** Twitter's [anonymized production
  cache traces](https://github.com/twitter/cache-trace)
  ([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)),
  clusters 1, 19, 39 and 52. Hash the second CSV field with 64-bit
  FNV-1a followed by the SplitMix64 finalizer. Count every request
  for the object, irrespective of operation, size, TTL or timestamp.
  These are popularity histograms. They do not measure cache hits.
* **Recorded web events.** From the ClickHouse
  [anonymized Yandex Metrica sample](https://clickhouse.com/docs/get-started/sample-datasets/anon-web-analytics-metrica),
  take `hits_v1` fields 11 (`UserID`) and 8 (`ClientIP`) as separate
  columns. Keep the low 32 bits of the address.
* **Public network data.** From Stanford SNAP's
  [US patent citations](https://snap.stanford.edu/data/cit-Patents.html)
  take the target of each directed edge. From the
  [Stack Overflow interaction network](https://snap.stanford.edu/data/sx-stackoverflow.html)
  take the source and target user IDs in order, packed as
  `(source << 23) | (target & 0x7fffff)`. Skip comment lines.
* **Recorded trips.** Use the [NYC Taxi and Limousine Commission](https://www.nyc.gov/site/tlc/about/tlc-trip-record-data.page)
  January 2024 yellow taxi records in file order. Keep trips with
  both locations and a positive pickup timestamp. Pack the two zones
  in nine bits each, then 16 bits of pickup hour since the epoch,
  reading the local timestamp as written.
* **Text-derived keys.** Take [enwik8](https://mattmahoney.net/dc/textdata.html),
  a Wikipedia XML sample, including markup. Interpret each overlapping
  eight-byte window as one big-endian integer. This counts byte patterns,
  a different job from identifying passages.

Setup, all increments, complete enumeration into one output and
disposal are timed. Input projection and answer checking are outside.
On Linux a separate [replay](trajectory.cpp) measures the peak increase
in process RSS above the prepared input. Each map starts
in a fresh child. Writing the output counts, including the first touch
of each of its pages. The replay builds the reference histogram and
checks every pair after sampling.
Requested table bytes are sampled after enumeration and before disposal.
Every column has five placement seeds and circular starting positions,
with three timed repetitions after one warm-up. These are repeated uses
of one source column. The median gives each column one vote, so four
of ten are cache workloads. They never enter the 15-setting overview.

### Prepare a column

[The projector](../tools/columns.py) works offline. It writes flat
little-endian 64-bit columns only after checking the [expected hashes](columns.sha256).
Source files remain separate. With eight logical CPUs and the
[quick comparison](README.md#one-short-comparison) already built,
try `wiki` alone. The compressed download is about 35 MiB.

```sh
mkdir -p build/sources
curl -fLsS https://mattmahoney.net/dc/enwik8.zip -o build/sources/enwik8.zip
python3 tools/columns.py build/sources wiki
python3 tools/survey.py wiki job=group workers=1,8 requests=2500000 \
  order=recorded labels=original reserve=0 width=128 window=2048 \
  dataset=wiki --data wiki=build/columns/wiki.u64 --cross workers \
  --seed 611897 --walks 5 --samples 3
python3 tools/decision.py wiki --base boost --by workers
```

The 2,500,000 overlapping windows give **1,118,567 groups**.
On Linux, replay one of the eight-worker cells to see the physical
cost of producing that histogram. This needs only the same column.

```sh
make -j4 build/benchmark/trajectory
IKEA_HT_TRAIN=build/columns/wiki.u64 build/benchmark/trajectory \
  job=group dataset=wiki workers=8 requests=2500000 order=recorded \
  labels=original reserve=0 width=128 window=2048 seed=2225872010
```

Match `seed` and `trace` to `runs/wiki/summary.csv`. Subtract
`baseline_rss` from `peak_rss` in each row to get bytes above the
prepared input. That includes writing **17,897,072 output bytes**.
The [full comparison](../docs/Performance.md#counting-recorded-events)
combines five placements per map and worker count.

### All ten columns

Place the files below alongside `enwik8.zip` in `build/sources`.
The books for `text` are [prepared separately](Reproduce.md#throughput-on-one-machine).

| Column | Compressed input |
|---|---|
| `cluster1`, `cluster19`, `cluster39`, `cluster52` | `clusterN.sort.zst` for each N, from [CMU PDL](https://ftp.pdl.cmu.edu/pub/datasets/cacheDatasets/twitter/) |
| `address` and `user` | [hits_v1.tsv.xz](https://datasets.clickhouse.com/hits/tsv/hits_v1.tsv.xz) |
| `patent` | [cit-Patents.txt.gz](https://snap.stanford.edu/data/cit-Patents.txt.gz) |
| `pair` | [sx-stackoverflow.txt.gz](https://snap.stanford.edu/data/sx-stackoverflow.txt.gz) |
| `taxi` | [yellow_tripdata_2024-01.parquet](https://d37ci6vzurychx.cloudfront.net/trip-data/yellow_tripdata_2024-01.parquet) |

The cache archives can be tens of gigabytes each. Only the prefix
containing the first 2.5 million rows is needed. A server that supports
HTTP ranges can supply a prefix. Increase its length if decompression
ends early. The file names and final column hashes stay the same.
Use the `duckdb` Python package for taxi data and `zstandard` on Python
versions without `compression.zstd` for cache data.

```sh
python3 tools/columns.py build/sources
python3 tools/evaluate.py records --tag report --fetch-boost
```

Each source retains its own terms. A different edition or row order
belongs in a [separate comparison](README.md#try-a-different-workload).

## Controlled streams

The growth and memory studies use synthetic streams independent of the
two summaries above.

* `pauses` starts with an empty map. It writes 2,097,152 distinct
  shuffled wide IDs with full-width payloads, with no hint or full
  reservation. The three submission sizes use the same keys, payloads,
  placement seed and 256-probe waves. `settlement` changes where the
  input ends. Each size gets its own shuffle.
* `growth` uses 290,129–2,031,031 keys, wide IDs and payloads, a
  quarter or full reservation and 256 rows per submission.
* `capacity` crosses 52,127, 93,757, 189,811, 332,059, 527,321, 934,401,
  1,531,231 and 2,800,417 distinct rows with spaced and wide keys,
  two and eight significant payload bytes, zero and full reservation
  and one and eight workers. Each combination counts once after
  combining five placements. `readers` builds the smaller lookup index
  with one, two, four or eight writers for eight readers.
* `queued` uses the read job above with a different seed. Individual
  requests and spans of 2,048 share one completion boundary per pass.
  Every output position is checked.
