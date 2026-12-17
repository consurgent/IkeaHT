// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <ikea/ht.hpp>
#include <iostream>
#include <iterator>

#include "drivers.hpp"

namespace ht = ikea::ht;

struct Event {
  std::uint32_t id;
  bool active;
};

int main() {
  constexpr unsigned workers = 2;
  ht::table<std::uint32_t, std::uint64_t> counts({.workers = workers});
  constexpr Event events[] = {{7, true}, {9, true}, {7, false}, {7, true}, {5, false}, {7, true}};

  // Each producer can submit any key, including one another producer updates.
  auto results = example::drive(counts, [&](unsigned i, auto& h, const auto& stop) {
    auto add = h.bind(ht::op::modify, [](auto, bool, auto& n) noexcept { ++n; });
    for (auto j = i; j < std::size(events) && !stop; j += workers)
      if (events[j].active)
        add(events[j].id);
  });
  for (auto& result : results)
    if (!result)
      return 1;

  // After joining, one thread can take turns settling the owners.
  while (!counts.settled())
    for (unsigned i = 0; i < workers; ++i)
      counts.maintain(i);
  if (!counts.freeze())
    return 1;
  std::uint64_t total = 0;
  auto h = counts.prepare();
  auto scan = h.bind(ht::op::scan, [&](auto row) { total += row.value; });
  scan();
  h.close();
  while (counts.pending())
    counts.progress();
  auto scanned = h.outcome();
  if (!scanned || scanned.delivered != 2 || total != 4)
    return 1;
  std::cout << total << " active events for " << counts.size() << " keys\n";
}
