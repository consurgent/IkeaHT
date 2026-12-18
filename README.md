# IkeaHT

**IkeaHT is a compact C++20 hash map and set for data-intensive applications.**
It’s header-only. Keys and values have fixed sizes of up to eight bytes each.

In a join, a group-by or a text search, the next key is often ready
before the last lookup finishes. IkeaHT overlaps these memory accesses.
It [stores part of each key](docs/Architecture.md#paying-for-a-key-once)
in its location and fingerprint, so more of the index fits in cache.

<!-- Give a sense of the payoff before introducing the scheduling contract.
     Show physical memory during growth separately from live index size. -->

* **Parallel throughput.** On Ryzen 9700X, Graviton4 and M4 Pro, eight
  workers built an index at **2.18–6.02×** and grouped events
  at **1.96–4.07×** the throughput of the [fastest measured Boost option](#throughput)
  within the same worker budget.
* **Peak RAM.** Growing from empty without a size hint used **55% less
  with one writer and 48% less with eight** than Boost at the median
  across [32 settings](docs/Performance.md#room-to-grow) per team on Ryzen.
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

Probing a 2.8-million-key index on one worker, IkeaHT led on Ryzen
and M4 Pro and ran close to Boost on Graviton4. Small dictionaries
benefit less from compression. For sporadic or dependent lookups,
an ordinary flat map gives a simpler path to an immediate answer.

<picture>
  <source media="(max-width: 720px)" srcset="docs/figures/overview-stacked.svg">
  <img src="docs/figures/overview.svg" alt="IkeaHT throughput relative to Boost for seven jobs.
    For grouping, going from one to eight workers lifts the ratio
    from 1.03 to 4.07 on Ryzen 9700X, from 0.83 to 3.44 on Graviton4
    and from 0.69 to 1.96 on M4 Pro. With eight workers IkeaHT also
    leads on all three machines for construction, counter updates and
    passage matching. Joins range from 0.88 to 2.57 times Boost’s rate.
    For reads, one Ryzen worker achieves 1.82 to 2.70 times Boost’s
    throughput with 2.8 million keys and 1.13 to 2.09 times with
    52,000 keys. Boost leads on breadth-first search on every machine
    at both worker counts.">
</picture>

**At 2×, IkeaHT finishes in half the time.** Ranges span the
[settings for each job](docs/Performance.md#throughput-by-workload),
such as 5% and 95% hits for reads. Equal rounded endpoints appear once.
Green favors IkeaHT, orange favors Boost and gray means the lead
changes. For each setting and worker budget, Boost gets its fastest
measured native operation and team size, including serial flat map.
That choice holds across all five paired inputs and placements.
Rates combine by geometric mean.

In [single-worker tests on Ryzen](docs/Performance.md#single-worker-streams),
Boost’s flat map outpaced Abseil and Folly F14 on reads and mixed
traffic, finishing close behind F14 on writes.

**What’s timed.** Build includes setup and final maintenance. Group
returns every count and frees the map. Count updates and reads start
with populated maps. Join, breadth-first search and passage matching
pay for one build and six passes. Read-only jobs use frozen IkeaHT.
Six jobs use generated inputs. The seventh [matches passages](bench/Inputs.md#seven-operators)
from Shakespeare and *Moby-Dick* against a Shakespeare index. Each
unique 12-byte match votes for its source.

## Growing from empty

Building an index can require more RAM than keeping it. On Linux,
IkeaHT commits new pages and releases old ones as it moves entries.
Only parts of the old and new index need to be resident together.

<picture>
  <source media="(max-width: 720px)" srcset="docs/figures/growth-stacked.svg">
  <img src="docs/figures/growth.svg" alt="Memory and pauses during 2,097,152 insertions without a size hint.
    IkeaHT’s resident memory rises gradually to 46.36 mebibytes above
    the prepared input and finishes at 45.92. Boost climbs in steps.
    Near 860,000 keys it briefly reaches 48.32 mebibytes. Near
    1.72 million it peaks at 96.32, then settles at 64.54.
    The same two resizes stand out in the pause measurements.
    In the block of 16,384 inputs around the first, the median
    longest turn takes 8.97 milliseconds for Boost and 29 microseconds
    for IkeaHT. At the second it takes 18.45 milliseconds for Boost
    and 35 microseconds for IkeaHT. Across all 15 builds the worst
    turns take 18.64 milliseconds for Boost and 98 microseconds for
    IkeaHT.">
</picture>

One Ryzen 9700X worker submitted 64 rows per turn, with separate
replays for RAM and pauses. Without a size hint, peak RAM above the
input was **1.01× the final footprint** for IkeaHT and **1.49×** for
Boost. Stems mark peaks between samples. Each step up the pause
scale is ten times longer. Across 15 builds the median longest pause was
**80 µs versus 18.45 ms**. These pauses measure
[time until the caller regains control](docs/Performance.md#time-away-from-the-application).
Requests can still be queued at that point. Touching reserved pages
for the first time, waiting for another writer or finishing a migration
in one go can take longer.

Across the 15 Ryzen throughput settings, [live indexes](docs/Performance.md#space-for-a-live-index)
requested **44% less space** than Boost at the median with both one and
eight workers. For peak RAM including output, see [grouping cache requests,
web visits and trips](docs/Performance.md#counting-recorded-events).

## Build and test

[Version 0.2.0-rc.3](docs/Integration.md) requires a little-endian
target and consistent target options across translation units.
The [example](examples/count.cpp) needs only the `include` tree.

```sh
mkdir -p build
c++ -std=c++20 -O3 -pthread -Iinclude examples/count.cpp -o build/count
./build/count
```

[Vendoring and CMake](docs/Integration.md#vendoring-the-library) ·
[Run the tests](docs/Integration.md#testing-a-build) ·
[Compare two maps](bench/README.md#one-short-comparison)

Copyright 2026 Ashton Six. Licensed under [Apache 2.0](LICENSE).
See [NOTICE](NOTICE) for attribution.
