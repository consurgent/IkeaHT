# IkeaHT

**IkeaHT is a compact hash map and set for data-intensive applications in C++17 and later.**
It’s header-only. Keys and values have fixed sizes of up to eight bytes each.

In a join, a group-by or a text search, the next key is often ready
before the last lookup finishes. IkeaHT overlaps these memory accesses.
It [stores part of each key](docs/Architecture.md#paying-for-a-key-once)
in its location and fingerprint, so more of the index fits in cache.

<!-- Give a sense of the payoff before introducing the scheduling contract.
     Show physical memory during growth separately from live index size. -->

* **Parallel writes.** With eight workers and 125,000 entries or more,
  IkeaHT built an index at **3.1–8.6×** and grouped events at
  **1.4–4.9×** the throughput of the [fastest Boost option](#throughput)
  within the same worker budget, on Ryzen 9700X and Graviton4.
* **Steady speed.** A flat map slows down when it can't guess which keys
  are present. With half of them present in a table of three
  million, one Ryzen worker looked up, updated and erased
  keys at [**2.9–3.8×**](docs/Performance.md#present-and-absent-keys) Boost’s rate.
* **Peak RAM.** Growing from empty to two million pairs peaked at
  **46 MiB**, against **96 MiB** for Boost. [Narrow values](docs/Performance.md#recorded-keys)
  save more.
* **Short resize pauses.** [Incremental growth](#growing-from-empty)
  lets the application run between small steps of a resize.

[Parallel walkthrough](docs/Using.md) · [API](docs/Reference.md) ·
[Performance](docs/Performance.md) · [Integration](docs/Integration.md)

## Count an event stream

```cpp
#include <cstdint>
#include <ikea/ht.hpp>
#include <iostream>

namespace ht = ikea::ht;

int main() {
  ht::table<std::uint32_t, std::uint64_t> counts;
  std::uint64_t answer = 0;
  auto h = counts.prepare();
  auto add = h.bind(ht::op::modify, [](auto, bool, auto& count) noexcept { ++count; });
  auto get = h.bind(ht::op::get, [&](auto r) { answer = r.value; });

  const std::uint32_t events[] = {3, 4, 4, 1};
  add(events);
  add(4);
  get(4);
  h.close();
  while (counts.pending())
    counts.progress();
  if (!h.outcome() || answer != 3)
    return 1;
  std::cout << "4 occurred " << answer << " times\n";
}
```

The lookup sees all three increments. A handle preserves order for
the same key across individual and span submissions. Results carry
their submission index and can arrive in any order, even during
submission. **Close ends submission.** Drive progress to completion
and check the [outcome](docs/Reference.md#reading-a-failed-outcome).

The [parallel walkthrough](docs/Using.md#build-together-then-read-independently)
extends this example. The application supplies the threads. Each worker
owns part of the mutable table and serves its peers. Freezing the table
lets readers work independently.

## Throughput

**IkeaHT pulls ahead as the table outgrows the cache or more workers
share it.** From three million entries, one Ryzen worker ran these jobs at
1.2–3.5× Boost’s rate. On Graviton4 one worker roughly matches Boost at
that size, and a team brings the lead. On one thread, a table small enough
for the processor’s own cache is better served by a flat map.

<picture>
  <source media="(max-width: 720px)" srcset="docs/figures/overview-stacked.svg">
  <img src="docs/figures/overview.svg" alt="IkeaHT’s throughput divided by Boost’s for tables of
    five thousand to 15 million entries. With eight workers IkeaHT
    leads from 125,000 entries up for updates, grouping and building on
    both machines. It builds 3.1 to 5.1 times as fast on Ryzen 9700X and
    3.5 to 8.6 times as fast on Graviton4. For lookups it is 2 to 3.5 times
    as fast from three million entries on Ryzen and slightly
    ahead there on Graviton4. With one worker Boost leads on most
    small tables. IkeaHT passes it on Ryzen as the table outgrows the cache
    and draws level on Graviton4.">
</picture>

**At 2×, IkeaHT finishes in half the time.** Boost gets its fastest
option for each worker budget, including a serial flat map. Lookups read a
frozen table. Update increments existing counters. Group counts events
from an empty table and returns every count. Build ends with an index
ready to use.

**Graph searches** follow the same pattern as lookups, because IkeaHT can
look up a whole frontier at once. With 256 paths to follow through
three million links, one Ryzen worker was [3.1× as fast](docs/Performance.md#following-links)
as Boost. A walk along a single path has nothing to overlap, and suits a
flat map better.

The [performance guide](docs/Performance.md) has the times behind this
figure. It also covers popular keys, recorded data and larger teams.

## Growing from empty

Building an index can require more RAM than keeping it. On Linux,
IkeaHT commits new pages and releases old ones as it moves entries.
Only parts of the old and new index need to be resident together.

<picture>
  <source media="(max-width: 720px)" srcset="docs/figures/growth-stacked.svg">
  <img src="docs/figures/growth.svg" alt="Memory and pauses while one Ryzen worker inserts two
    million pairs without a size hint. IkeaHT’s resident memory rises
    gradually to 46 mebibytes. Boost’s climbs in steps and
    peaks at 96 mebibytes during its last resize, then settles at 64.
    At that resize Boost keeps control for 18 milliseconds.
    IkeaHT’s longest pauses stay near a tenth of a millisecond.">
</picture>

One Ryzen worker inserted 64 pairs at a time without a size hint. IkeaHT’s
peak stayed within 1% of its final size. Boost’s was 1.5× its final size,
because a resize needs the old and new arrays together. The longest wait
for a call to return was about **0.1 ms for IkeaHT and 18 ms for Boost**.
Some requests can still be queued when a call returns. Touching
reserved pages for the first time, waiting for another writer or
finishing a migration in one go [can take longer](docs/Performance.md#growing).

## Build and test

[Version 0.2.0-rc.3](docs/Integration.md) requires a little-endian
target. Use the same C++ standard and target options across translation units.
The [example](examples/count.cpp) needs only the `include` tree.

```sh
mkdir -p build
c++ -std=c++17 -O3 -pthread -Iinclude examples/count.cpp -o build/count
./build/count
```

[Vendoring and CMake](docs/Integration.md#vendoring-the-library) ·
[Run the tests](docs/Integration.md#testing-a-build) ·
[Measure performance](bench/README.md)

Copyright 2026 Ashton Six. Licensed under [Apache 2.0](LICENSE).
See [NOTICE](NOTICE) for attribution.
