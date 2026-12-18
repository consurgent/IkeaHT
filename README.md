# IkeaHT

**IkeaHT is a compact C++20 hash map and set for data-intensive applications.**
It’s header-only. Keys and values have fixed sizes of up to eight bytes each.

In a join, a group-by or a text search, the next key is often ready
before the last lookup finishes. IkeaHT overlaps these memory accesses.
It [stores part of each key](docs/Architecture.md#paying-for-a-key-once)
in its location and fingerprint, so more of the index fits in cache.

[Walkthrough](docs/Using.md) · [Reference](docs/Reference.md) · [Architecture](docs/Architecture.md) · [Integration](docs/Integration.md) · [Benchmark](bench/README.md)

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

## Build and test

Use a little-endian Linux target. All translation units that
include IkeaHT must use the same instruction set options.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Copyright 2026 Ashton Six. Licensed under [Apache 2.0](LICENSE).
