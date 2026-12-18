# Checking the limits of a comparison

[Performance guide](../../docs/Performance.md) · [Measurement index](README.md) · [Run the survey](../Reproduce.md)

The [seven jobs](../Inputs.md#seven-operators) give a fixed point of
comparison. These checks change one of the conditions an application
can impose. They have no weight in the throughput chart.

## Run order

The maps see the same inputs. They can still inherit different cache,
allocator and thread startup costs. The survey rotates the starting
strategy across inputs and the execution order between passes. To
check the effect, repeat a cell with its original `strategies`, reverse
that list, then launch the executable separately for each strategy.
Keep the seed, CPU list, repetition count and verification unchanged.
Use the [same clocks](../Operators.md) in every case.

Here is one setting per job on Ryzen 9700X. The numbers are IkeaHT
throughput divided by Boost throughput, geometric means over the same
five inputs per row. The three checks use a fresh build and keep
each map's published strategy fixed. Within the eight-worker budget
Boost uses one worker for the first three jobs and eight readers for
the others.

| Job | Published | Repeat | Reverse | Separate processes |
|---|---:|---:|---:|---:|
| Build, fully reserved | 6.02 | 6.50 | 6.44 | 5.89 |
| Group | 4.07 | 4.21 | 4.25 | 3.68 |
| Count, 30% on four keys | 4.16 | 4.19 | 4.09 | 3.34 |
| Read, 2.8 million keys, 95% hits | 1.90 | 1.96 | 2.09 | 2.10 |
| Match passages, other book | 3.66 | 3.83 | 3.50 | 3.45 |
| Join, 7% selected | 2.57 | 2.50 | 2.19 | 1.80 |
| BFS, three levels | 0.91 | 0.94 | 0.95 | 0.80 |

For the join, IkeaHT setup went from 0.56 ms in the repeat to 0.97 ms
in isolation. Its first pass took 0.21 and 0.19 ns per input respectively.
The short BFS was close enough to reverse in another run. With the
original executable the same three checks gave 0.87, 1.16 and 0.83.
Isolation changes several conditions together. These repeats test
sensitivity and cannot attribute the difference to any single cause.

## Keys as they arrive

The [adaptive recipe](../Reproduce.md#test-a-conclusion-on-new-inputs)
follows hit rate with both input shapes. Each machine confirmed five
levels on each of five walks. Search can visit different levels on
different machines. The [submission results](submission.csv) include
all 25 per machine. Filter to `common=1` for the **21 identical
inputs** on Ryzen 9700X, Graviton4 and M4 Pro.

Each row pairs a sequence of individual calls with spans of 2,039
keys on one mutable worker. Both write an indexed output, with one
completion for 357,047 requests and a probe width of 256. Boost uses
flat map `find` in both cases. Values are median ns per query over
four rotations after the first. Divide span time by individual time
and take the geometric mean across matching rows to compare rates.
For example, after [building the drivers](../README.md), repeat the
first input with

```sh
for width in 1 2039; do
  build/benchmark/slice task=read entries=1071533 requests=357047 \
    seed=23364517 domain=spaced value_bytes=8 hit=0 pattern=periodic \
    window=$width probes=256 reps=4
done
```

## Following links

The [completion check](completion.csv) uses one Ryzen worker, one
settled frozen map and one Boost flat map. Both reserve for the full
population. Each unsigned 64-bit key maps to the next in a ring.
For each placement seed, use [`encode`](../case.hpp) with `domain=wide`
on rows 0 through `entries - 1` in order. Link the last to the first.
All lookups hit.

* **dependent** starts `width` cursors at equal intervals around the
  ring. Advance every cursor one hop, taking its next key from the
  result. After `entries / width` levels each cursor must end at the
  next starting point. The traversal visits every key once.
* **column** supplies those same keys in level order up front. It
  still calls for a complete output at every level. Both maps fill a
  preallocated column. Check every answer.
* **queued** supplies the ring in insertion order, one key at a time,
  with one completion for the whole column. Zero denotes this case.

IkeaHT prepares a handle and binds a visitor per completion, submits
one key or a span, closes, drives until done and checks the outcome.
Boost calls `find` and consumes each value directly. For dependent
paths IkeaHT alternates two cursor arrays. Boost can update in place.
Exclude construction, allocating the columns and checking answers.
Shuffle the order of the jobs, vary the starting offset each rotation
and alternate the map that goes first. Take the median ns per lookup
of four rotations after one warm-up, then the geometric mean across
five seeds. Table size and the work between lookups can move the
crossover considerably.

## Adding readers

On Ryzen, a frozen map with 11,201,123 keys used 128.5 MiB of
storage. Four readers took 2.55 ns per query. Eight took 2.43 ns
and raised total CPU time from 10.15 to 19.26 ns per query.
The same increase at 52,127 keys took elapsed time from 0.95 to
0.50 ns. Neither team waited for transport. The larger working set
puts more pressure on shared memory. The clocks alone cannot identify
a bandwidth limit.

To repeat the two endpoints, use the [read driver](../ownership.cpp)
on one thread per physical core. Adjust the CPU numbers for the host.

```sh
for entries in 52127 11201123; do
  for seed in 1035558518 1816110613; do
    for workers in 4 8; do
      cpus=0,1,2,3
      if [ "$workers" = 8 ]; then cpus=0,1,2,3,4,5,6,7; fi
      build/benchmark/ownership job=read workers=$workers cpus=$cpus \
        entries=$entries seed=$seed requests=1930939 window=2048 \
        probes=256 width=256 hit=95 value_bytes=2 domain=wide \
        stream=independent reps=3 strategies=ikeaht,frozen,boost
    done
  done
done
```

Compare the `frozen` rows.
Take medians after the initial rotation and geometric means across
the two seeds. The exploratory seeds 572140019 and 1652414572 gave
1.06× at the large end and 2.11× at the small end.

## Waiting for an owner

On Ryzen, eight writers each submitted 32,768 increments in spans
of 256, with four credits per destination and a result for each
key. One owner received the hot key, which accounted for 65% of
updates. The rest were uniform over 8,192 possible keys. With a
core per writer the longest submission in three trials took 71 µs.
Delaying that owner by 2 ms before its first submission raised the
maximum to 2.09 ms. With the delay and eight writers sharing two
cores, it reached 2.76 ms.

The [driver loop](../../examples/drivers.hpp) kept each writer serving
peers after its own submissions ended. With two four-writer tables
sharing two cores, we also stopped input on each table after one
producer raised an exception. Every accepted increment delivered a
result and the totals checked out. These cases require each driver
to get time on a CPU. A blocked owner can hold up the whole team.

## Between two updates

The [short reports](cycles.csv) use the [same index layout and key
generator](README.md#alternating-reads-and-updates) as the full passes.
Start settled with eight persistent drivers. Increment 8,192 counters
at rows `floor(i * 1889653 / 8192)` for `i` starting at zero. Drain the
writers. Read a slice of the reversed key column at the recorded
offset, split evenly among the workers. Finish ready to write again.
Verify every answer and check settlement outside the clock.

One plan stays mutable. The other pays to settle, freeze, retire the
old transport, read directly and unfreeze. Both include updates, the
drivers' service loops and synchronization. Wall time runs from the
first driver starting to the last returning. CPU sums the eight
threads. Keep the two plans together at each query count, shuffle
the counts and alternate which plan goes first. Each of five seeds
contributes four pairs after warm-up.

At 49,152 queries the median ratio of mutable to frozen elapsed time
was 0.98 when freezing went first and 1.33 when it went second. A
second report can reuse warm pages and cache lines. At 262,144 queries
the corresponding ratios were 1.16 and 1.55. A full pass is a poor
way to predict the exact cost of a small report.

## The same counts in a different order

Replay the [ten columns](../Inputs.md#ten-count-columns) with one
writer and no reservation. Use placement seeds 170051, 421087 and
713243. Rotate each stream as in [grouping](../grouping.hpp), then
run the same data reversed, shuffled or sorted. Settle and verify every
count. Eight columns kept the same field widths throughout. Sorting
user pairs reduced the suffix from three bytes to two. Sorting visitor
IDs widened the count from one byte to two.

Starting from the original citation counts, add 2³² to the first
counter in key order and restore it. Repeat for the first 1% and
then the first sixteenth, rounding down. Settle and verify after
each change. Median `stats().storage_bytes` rose from 4,841,280 to
5,248,832 after the 1% trial, all in regional overflow. After the
last trial the value field stayed at five bytes and storage at
11,132,736 bytes. These are retained table allocations. The
[resident peaks](records.csv) measure a separate question, including
the output, on the original data without artificial changes.
