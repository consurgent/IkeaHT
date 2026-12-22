# Performance guide

IkeaHT does best when there is a lot to do at once. Its lead over a
conventional flat map grows with three things.

* **The table outgrows the cache.** IkeaHT packs entries into fewer
  bytes and overlaps the memory accesses that remain.
* **Several workers share the table.** Each key has one owner, so
  writers never fight over a cache line.
* **Keys are hard to predict.** The time per key hardly changes with the
  share of keys that are present.

Three things favor a flat map. A table of a few thousand entries
already fits in the processor's first caches. A lookup that has to wait
for the previous answer can't overlap with anything. And a few very
popular keys keep one owner busy while they stay in a flat map's fastest
cache.

This guide puts numbers on each. Every pair is **IkeaHT / Boost** and
the numbers are nanoseconds per key unless the text says otherwise, so
lower is better. The [last section](#how-these-were-measured) explains the
method. To test your own machine, or a column of your own keys, see
[measuring performance](../bench/README.md).

## Table size

<picture>
  <source media="(max-width: 720px)" srcset="figures/overview-stacked.svg">
  <img src="figures/overview.svg" alt="IkeaHT’s throughput divided by Boost’s for tables of
    five thousand to 15 million entries. With eight workers IkeaHT
    leads from 125,000 entries up for updates, grouping and building on
    both machines. It builds 3.1 to 5.1 times as fast on Ryzen 9700X and
    3.5 to 8.6 times as fast on Graviton4. For lookups it is 2 to 3.5 times
    as fast from three million entries on Ryzen and slightly
    ahead there on Graviton4. With one worker Boost leads on most
    small tables. IkeaHT passes it on Ryzen as the table outgrows the cache
    and draws level on Graviton4.">
</picture>

* **Look up** probes a read-only table. It averages runs with 5%, 50%
  and 95% of keys present.
* **Update** increments counters that already exist.
* **Group** counts events by key from an empty table, then reads out
  every group and frees the table. It averages runs where 5% and 50% of
  the events start a new group.
* **Build** inserts distinct keys. It averages runs with and without a size
  hint.

On one Ryzen worker the lead opens where Boost’s table no longer fits in
the 32 MiB last-level cache. Eight workers change the picture much earlier
for anything that writes. Graviton4 overlaps ordinary lookups well by
itself, so IkeaHT gains less from its own overlapping there and
more from its team.

These are the times behind the figure, with the number of workers last in
each label. Boost gets the fastest of its choices for
each budget. For writing with a team these are a concurrent map shared by
all, or a flat map with one worker. IkeaHT can also use fewer workers than
it is given.

<!-- table: sizes -->
| Entries | 1K | 5K | 25K | 125K | 600K | 3M | 15M |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen 9700X · Look up · 1 | 2.24 / 2.45 | 2.25 / 2.78 | 2.47 / 3.8 | 2.72 / 3.21 | 3.37 / 4.33 | 3.78 / 9.71 | 4.83 / 16.8 |
| Ryzen 9700X · Look up · 8 | 0.312 / 0.321 | 0.324 / 0.35 | 0.34 / 0.503 | 0.352 / 0.43 | 0.435 / 0.548 | 0.571 / 1.42 | 1.24 / 2.49 |
| Ryzen 9700X · Update · 1 | 3.1 / 1.16 | 2.78 / 1.46 | 2.8 / 2 | 3.04 / 2.27 | 3.74 / 2.93 | 5.46 / 12.3 | 8.58 / 20 |
| Ryzen 9700X · Update · 8 | 0.631 / 1.17 | 0.682 / 1.47 | 0.624 / 1.95 | 0.597 / 1.01 | 0.706 / 0.909 | 1.03 / 2.02 | 2.89 / 4.18 |
| Ryzen 9700X · Group · 1 | 8.87 / 2.6 | 4.25 / 2.23 | 3.16 / 2.33 | 3.36 / 4.18 | 3.75 / 4.46 | 4.68 / 7.38 | 6.08 / 12.3 |
| Ryzen 9700X · Group · 8 | 8.82 / 2.6 | 4.28 / 2.26 | 3.21 / 2.33 | 2.23 / 4.25 | 1.2 / 4.42 | 1.2 / 5.34 | 1.78 / 6.23 |
| Ryzen 9700X · Build · 1 | 5.3 / 5.06 | 4.39 / 4.37 | 4.4 / 4.4 | 9.07 / 6.31 | 10.8 / 11.8 | 13.3 / 16 | 17.5 / 30.2 |
| Ryzen 9700X · Build · 8 | 5.34 / 5.08 | 4.41 / 4.44 | 4.48 / 4.41 | 2.05 / 6.44 | 2.26 / 11.4 | 3.37 / 16 | 5.97 / 25.6 |
| Graviton4 · Look up · 1 | 7.69 / 4.71 | 7.78 / 5.05 | 8.07 / 6.42 | 9.01 / 6.01 | 9.94 / 7.28 | 11.4 / 13.1 | 16.2 / 18.6 |
| Graviton4 · Look up · 8 | 1.03 / 0.582 | 1.05 / 0.625 | 1.06 / 0.807 | 1.09 / 0.768 | 1.26 / 1.15 | 1.48 / 1.64 | 2.03 / 2.32 |
| Graviton4 · Update · 1 | 10.5 / 2.77 | 10.2 / 2.83 | 10.2 / 3.98 | 10 / 4.77 | 13.3 / 6.63 | 16.3 / 15.4 | 22.3 / 21 |
| Graviton4 · Update · 8 | 1.53 / 2.71 | 1.87 / 2.85 | 1.61 / 3.98 | 1.5 / 4.78 | 1.77 / 6.68 | 1.78 / 5.51 | 2.87 / 5.18 |
| Graviton4 · Group · 1 | 24.2 / 5.14 | 14.7 / 4.8 | 11.9 / 6.63 | 12.6 / 8.43 | 13.5 / 8.45 | 15.7 / 12.2 | 18.6 / 19.4 |
| Graviton4 · Group · 8 | 24.2 / 4.97 | 14.7 / 4.82 | 11.9 / 6.47 | 6.11 / 8.31 | 3.41 / 8.57 | 3.05 / 12.2 | 3.31 / 16.3 |
| Graviton4 · Build · 1 | 17.8 / 13 | 15.3 / 11.4 | 15.2 / 11.8 | 26.3 / 19.6 | 28.9 / 24.4 | 32.6 / 30.9 | 40.3 / 54.5 |
| Graviton4 · Build · 8 | 17.9 / 13.2 | 15.3 / 11.4 | 15.2 / 11.8 | 5.63 / 19.7 | 4.93 / 24.3 | 5.72 / 30.9 | 6.12 / 52.6 |
<!-- end -->

## Present and absent keys

A flat map asks the processor to guess whether each key is present. Guesses
on a random mix often fail, and each failure can cost as much as the lookup.
IkeaHT predicts the answers for a whole wave from the fingerprints and
[handles the two outcomes separately](Architecture.md#separating-hits-from-misses).

These tables hold three million entries.

<!-- table: presence -->
| Keys present | 0% | 5% | 25% | 50% | 75% | 95% | 100% |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen 9700X · Look up · 1 | 2.05 / 3.32 | 2.8 / 5.37 | 3.56 / 9.79 | 4.31 / 12.6 | 4.49 / 13.4 | 4.56 / 13.6 | 4.61 / 13.9 |
| Ryzen 9700X · Look up · 8 | 0.621 / 0.434 | 0.722 / 0.723 | 0.873 / 1.36 | 0.983 / 1.83 | 1.04 / 1.97 | 1.09 / 2.17 | 1.09 / 2.14 |
| Ryzen 9700X · Update · 1 | 7.15 / 23.3 | 7.1 / 24 | 6.94 / 24.2 | 7.23 / 23 | 6.92 / 20.3 | 6.2 / 17.7 | 5.46 / 12.3 |
| Ryzen 9700X · Update · 8 | 1.77 / 14.5 | 1.79 / 14 | 1.88 / 12.3 | 1.79 / 9.45 | 1.63 / 6.35 | 1.19 / 4.78 | 1.03 / 2.02 |
| Ryzen 9700X · Erase · 1 | 3.63 / 4.38 | 3.79 / 6.97 | 3.83 / 11.8 | 3.98 / 15.1 | 4.16 / 16.9 | 4.24 / 18.1 | 4.04 / 18.5 |
| Ryzen 9700X · Erase · 8 | 0.705 / 1.29 | 0.744 / 2.28 | 0.79 / 6.2 | 0.84 / 10.9 | 0.862 / 14.9 | 0.888 / 17.8 | 0.862 / 18.3 |
| Graviton4 · Look up · 1 | 8.26 / 6.25 | 8.63 / 8.63 | 10.5 / 13.1 | 12.4 / 16 | 13.3 / 16 | 14 / 16.2 | 14.1 / 16.2 |
| Graviton4 · Look up · 8 | 1.44 / 0.73 | 1.52 / 0.971 | 1.68 / 1.57 | 1.81 / 2.02 | 1.85 / 2.22 | 1.88 / 2.24 | 1.88 / 2.22 |
| Graviton4 · Update · 1 | 19.9 / 29.6 | 19.8 / 30.8 | 19.6 / 31.1 | 21.7 / 27.4 | 21.1 / 21.5 | 19.5 / 19.6 | 16.3 / 15.4 |
| Graviton4 · Update · 8 | 2.31 / 29.7 | 2.34 / 30.7 | 2.28 / 31.2 | 2.4 / 22 | 2.34 / 13.3 | 2.17 / 11.4 | 1.78 / 5.51 |
| Graviton4 · Erase · 1 | 14.9 / 7.46 | 15.2 / 10.6 | 16.1 / 15.5 | 16.7 / 18.4 | 16.9 / 18.2 | 16.9 / 18.7 | 14.7 / 18.9 |
| Graviton4 · Erase · 8 | 1.95 / 3.75 | 2 / 5.16 | 2 / 11.4 | 2.03 / 18.4 | 1.99 / 18.2 | 1.95 / 18.8 | 1.74 / 18.9 |
<!-- end -->

With one Ryzen worker, Boost’s lookups take 3.3 ns when every key is
absent and 13 ns when half are present. IkeaHT’s stay between 2 and 5 ns.
Updates and erasures vary even less. Boost keeps an edge for lookups
that nearly always miss, where one glance at its control bytes settles the
answer.

## Keys per call

Pass a span if you have one, or submit keys one at a time as you find
them. Calls on the same handle feed the same waves.

<!-- table: calls -->
| Keys per call | 1 | 16 | 256 |
| --- | ---: | ---: | ---: |
| Ryzen 9700X · Look up · 25K · 1 | 3.53 / 2.22 | 3.23 / 2.24 | 2.93 / 2.19 |
| Ryzen 9700X · Look up · 25K · 8 | 0.848 / 0.285 | 0.799 / 0.277 | 0.741 / 0.271 |
| Ryzen 9700X · Look up · 3M · 1 | 5.29 / 13.9 | 4.97 / 13.9 | 4.63 / 13.8 |
| Ryzen 9700X · Look up · 3M · 8 | 1.19 / 2.25 | 1.12 / 2.24 | 1.09 / 2.19 |
| Ryzen 9700X · Update · 25K · 1 | 3.36 / 2.12 | 3.02 / 2.04 | 2.73 / 2.04 |
| Ryzen 9700X · Update · 25K · 8 | 0.757 / 2.06 | 0.669 / 2.02 | 0.612 / 1.96 |
| Ryzen 9700X · Update · 3M · 1 | 6.05 / 12.3 | 5.7 / 12.4 | 5.44 / 12.3 |
| Ryzen 9700X · Update · 3M · 8 | 1.1 / 4.35 | 1.05 / 2.03 | 1 / 2.04 |
| Graviton4 · Look up · 25K · 1 | 11.7 / 4.06 | 9.62 / 4.11 | 9.16 / 3.94 |
| Graviton4 · Look up · 25K · 8 | 2.05 / 0.506 | 1.77 / 0.501 | 1.72 / 0.509 |
| Graviton4 · Look up · 3M · 1 | 16.6 / 16.3 | 14.8 / 16.3 | 14.2 / 16.2 |
| Graviton4 · Look up · 3M · 8 | 2.21 / 2.23 | 1.94 / 2.23 | 1.89 / 2.23 |
| Graviton4 · Update · 25K · 1 | 12.8 / 4.06 | 11 / 4.01 | 10.3 / 3.93 |
| Graviton4 · Update · 25K · 8 | 1.95 / 4.09 | 1.7 / 3.99 | 1.62 / 3.99 |
| Graviton4 · Update · 3M · 1 | 19.3 / 15.5 | 16.8 / 15.6 | 16.4 / 15.5 |
| Graviton4 · Update · 3M · 8 | 2.11 / 15.5 | 1.83 / 5.86 | 1.77 / 5.42 |
<!-- end -->

One key per call costs IkeaHT 9–28% more than spans of 256. What matters
more is whether the *next key* is known before the last answer arrives.

## Following links

Here each answer is the next key. One path gives IkeaHT nothing to overlap,
and every step needs a new handle.

<!-- table: paths -->
| Independent paths per worker | 1 | 4 | 16 | 64 | 256 | 4,096 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen 9700X · 25K · 1 | 73.3 / 9.7 | 19.8 / 3.04 | 6.62 / 2.44 | 3.51 / 2.22 | 2.92 / 2.18 | 2.78 / 2.14 |
| Ryzen 9700X · 25K · 8 | 29.7 / 2.59 | 9.01 / 0.966 | 2.09 / 0.495 | 0.817 / 0.337 | 0.478 / 0.328 | 0.418 / 0.291 |
| Ryzen 9700X · 3M · 1 | 144 / 73.3 | 50.3 / 23.5 | 16.4 / 14.9 | 6.54 / 13.7 | 4.33 / 13.6 | 4.2 / 13.7 |
| Ryzen 9700X · 3M · 8 | 42.4 / 10.9 | 13.4 / 3.65 | 3.3 / 2.22 | 1.23 / 2.02 | 0.704 / 2 | 0.657 / 1.93 |
| Graviton4 · 25K · 1 | 141 / 17.1 | 39.8 / 5.61 | 17.7 / 4.27 | 11.2 / 4.01 | 9.52 / 3.92 | 9.03 / 3.9 |
| Graviton4 · 25K · 8 | 82.6 / 3.06 | 20.1 / 0.964 | 4.92 / 0.664 | 1.88 / 0.574 | 1.34 / 0.513 | 1.2 / 0.491 |
| Graviton4 · 3M · 1 | 248 / 95 | 78.7 / 28.8 | 27.9 / 17.5 | 16.7 / 16.2 | 15.4 / 15.9 | 15.2 / 15.8 |
| Graviton4 · 3M · 8 | 75.9 / 11.8 | 19 / 3.55 | 5.83 / 2.28 | 2.38 / 2.16 | 1.94 / 2.12 | 1.82 / 2.09 |
<!-- end -->

With three million entries on one Ryzen worker, IkeaHT breaks even at
around 16 paths and is over three times as fast from 256. On Graviton4 the two finish
level from about 64. With 25,000 entries every access hits the cache, so there
is nothing to gain from overlapping them.

So the shape of a search matters. A breadth-first search with
thousands of vertices in its frontier gains from IkeaHT once the graph
outgrows the cache. A walk along a single chain does not. A
[tutorial](Using.md#discover-a-breadth-first-frontier) shows how to
submit a frontier.

## Popular keys

Here a share of all updates goes to just four keys.

<!-- table: skew -->
| Updates sent to four keys | 0% | 30% | 90% |
| --- | ---: | ---: | ---: |
| Ryzen 9700X · 25K · 1 | 2.8 / 2 | 5.04 / 1.77 | 8.81 / 1.31 |
| Ryzen 9700X · 25K · 8 | 0.624 / 1.95 | 2.3 / 1.82 | 2.96 / 1.26 |
| Ryzen 9700X · 3M · 1 | 5.46 / 12.3 | 7.24 / 10.9 | 9.2 / 3.29 |
| Ryzen 9700X · 3M · 8 | 1.03 / 2.02 | 2.51 / 8.82 | 2.97 / 3.31 |
| Graviton4 · 25K · 1 | 10.2 / 3.98 | 14.9 / 3.46 | 25.2 / 2.51 |
| Graviton4 · 25K · 8 | 1.61 / 3.98 | 3.18 / 3.46 | 10.3 / 2.51 |
| Graviton4 · 3M · 1 | 16.3 / 15.4 | 22.1 / 13.9 | 22.6 / 5.88 |
| Graviton4 · 3M · 8 | 1.78 / 5.51 | 6.53 / 13.9 | 5.82 / 5.9 |
<!-- end -->

One owner applies all updates to a key, so a team can't share out a
popular one. In a flat map the same key is just a cache hit. On the large
table a team still wins when 30% of updates go to four
keys. At 90% the lead is gone. If you expect a handful of
keys to dominate, total them in each worker and submit the totals.

## Recorded keys

The tables above use generated keys. This one counts how often each key
occurs in ten columns of 2.5 million recorded events. Both maps start
empty without a size hint, and return every key with its count.

<!-- table: columns -->
| Group by | Groups | ms, 1 worker | ms, 8 workers | Peak MiB, 1 | Peak MiB, 8 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cache key, cluster 1 | 12,157 | 7.28 / 4.62 | 2.11 / 4.64 | 0.508 / 0.398 | 4 / 0.438 |
| Web visitor | 56,578 | 16.8 / 6.77 | 3.75 / 6.36 | 0.797 / 3.18 | 2.14 / 3.08 |
| Client address | 103,745 | 16.1 / 7.39 | 3.49 / 6.83 | 0.75 / 3.05 | 1.11 / 3.01 |
| Cache key, cluster 52 | 534,998 | 26.5 / 24.1 | 5.11 / 24.2 | 6.22 / 24 | 7.73 / 24.8 |
| Taxi route and hour | 935,538 | 24.3 / 41.5 | 5.19 / 42.6 | 8.14 / 48 | 7.89 / 48 |
| Eight bytes of text | 1,118,567 | 26.6 / 40.6 | 6.13 / 40.8 | 12.6 / 48 | 13.8 / 48.1 |
| Cited patent | 1,149,174 | 20.9 / 45 | 4.73 / 45.1 | 4.95 / 48.1 | 5.97 / 48.1 |
| Cache key, cluster 19 | 1,513,749 | 38.4 / 51.5 | 8.89 / 50.6 | 16.6 / 48 | 18.3 / 49.6 |
| Pair of users | 2,252,112 | 37.7 / 84.1 | 11.3 / 84.5 | 19 / 96 | 20.5 / 99.2 |
| Cache key, cluster 39 | 2,317,680 | 44.3 / 84.5 | 10.8 / 83.5 | 24.9 / 96 | 26.4 / 96.1 |
<!-- end -->

Peak memory excludes the answers, which take 16 bytes per group with either
map. IkeaHT used 74% less at the median with one worker and 70% less with
eight. The exception is the first column, where
the boxes between eight workers outweigh a small table. In time, eight workers beat
Boost on every column. One worker does so from about a million groups.

The first columns come from Twitter's cache traces, a web analytics
sample, New York taxi trips, patent citations, Stack Overflow and Wikipedia.
[`bench/columns.py`](../bench/columns.py) lists the sources and the
license, and prepares the files.

## Space

IkeaHT stores part of each key in its location, and gives values only the
bytes they use. The types in the program stay 64 bits wide. This table
holds three million entries with room reserved for them.

<!-- table: width -->
| Values | Bytes per entry | ns, 1 worker | ns, 8 workers |
| --- | ---: | ---: | ---: |
| Row numbers | 14.1 / 22.4 | 8.02 / 12.3 | 2.36 / 12.3 |
| 1 byte | 11.3 / 22.4 | 8.13 / 12.3 | 2.31 / 12.4 |
| 2 bytes | 12.7 / 22.4 | 8.72 / 12.3 | 2.46 / 12.3 |
| 4 bytes | 15.5 / 22.4 | 8.31 / 12.4 | 2.48 / 12.5 |
| 8 bytes | 21.1 / 22.4 | 9.39 / 12.4 | 2.96 / 12.4 |
<!-- end -->

Fewer bytes also mean fewer cache misses, so the widest values are the slowest.
A key can shrink by another byte once the table is large enough for the
location to [hold more of it](Architecture.md#paying-for-a-key-once).

**Small tables with many writers take more.** Every writer owns at least
one region of 32,768 slots. An index of 50,000 wide keys and two-byte
values takes 621 KiB when built by one or two workers, 1.2 MiB with four and
2.3 MiB with eight. Boost's flat map takes 1 MiB. Any number of
readers can share a [frozen table](Reference.md#maintenance-and-transitions),
so build a small index with one or two workers and freeze it.

**A brief change can have a lasting cost.** Fields widen when wide values
become common and don't shrink again until you rebuild the table.

## Growing

<picture>
  <source media="(max-width: 720px)" srcset="figures/growth-stacked.svg">
  <img src="figures/growth.svg" alt="Memory and pauses while one Ryzen worker inserts two
    million pairs without a size hint. IkeaHT’s resident memory rises
    gradually to 46 mebibytes. Boost’s climbs in steps and
    peaks at 96 mebibytes during its last resize, then settles at 64.
    At that resize Boost keeps control for 18 milliseconds.
    IkeaHT’s longest pauses stay near a tenth of a millisecond.">
</picture>

Boost copies everything each time it doubles. While that happens both
arrays are in memory and the program waits. IkeaHT grows in smaller
steps, moves a few records along with each wave and gives
old pages back as it goes.

The top panel shows resident memory beyond the input. A spike is a peak
between two samples, which are 16,384 entries apart. The bottom panel shows
the longest time that any one call kept the thread, among the calls
between those samples. Each call passes 64 pairs. Both show the median of
nine runs. This is time until the *caller* regains control. Some of its
requests can still be queued.

Some calls take longer than the figure shows.

* **First touch.** With a large reservation the first few waves touch
  hundreds of new pages, which can take a few tenths of a millisecond.
* **Settling at once.** A program that wants to freeze the table has
  to finish any migration first. It can spread the calls to `maintain`
  out, or pay for the rest in one go.
* **Waiting for an owner.** A writer on a team can run out of
  credit and wait for a peer. If the system has taken that peer's core away,
  this takes as long as the interruption.

## More workers

![Throughput on Graviton4 for one to 96 workers and 15 million
entries. Lookups scale almost perfectly for both maps, reaching 5.9 billion a
second for IkeaHT and 3.7 billion for Boost. Updates reach 3.8 and 1.6 billion.
IkeaHT’s grouping rises from 77 million rows a second to 1.3 billion
at 64 workers, and its building from 36 to 520 million. Boost’s building
stays near 23 million whatever the number of workers, and its grouping rises
from 100 to 260 million.](figures/scaling.svg)

Reads and updates of existing keys keep scaling to 96 workers. Grouping and
building level off at 32 to 64. Boost builds this table fastest with a
single worker at most team sizes, so its line stays flat.

Two things limit a team. Readers of a table larger than the last-level cache
eventually share the memory's bandwidth. Writers pass keys to their owners
through boxes that [grow with the square](Reference.md#budgeting-memory)
of the team. If an earlier step already partitions the rows, it can
[send each row to its owner](Using.md#choosing-where-requests-run) instead.

## How these were measured

Every number is the median of three to seven fresh processes, each with
fresh keys, requests and placement. The runs for the two maps alternate. A
comparison stops as soon as its middle three ratios agree within 5%.
[`bench/publish.py`](../bench/publish.py) makes the measurements and
[`bench/report.py`](../bench/report.py) writes the tables and figures
here from the [results](../bench/results), which also hold CPU time and
memory for every run.

The keys are 64-bit integers without a pattern, in random order, and the
values fit in two bytes, unless a table says otherwise. Calls pass 4,096 keys
at a time. The clock covers submission, delivery and any
work that a table has put off. It excludes making the input and checking
the answers.

| Machine | Processor | Compiler |
|---|---|---|
| Ryzen 9700X | 8 cores, 32 MiB last-level cache | Clang 21 |
| Graviton4 | 96 Neoverse V2 cores, 36 MiB last-level cache, AWS `c8g.24xlarge` | Clang 21 |

Both maps are compiled with `-O3` for the native processor. Boost 1.90 is
`unordered_flat_map` for one worker and for shared reads, and
`concurrent_flat_map` for shared writes, with its bulk `visit` where that
is faster. Workers are pinned to separate cores that share a last-level
cache where possible.
