// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <exception>
#include <ikea/ht.hpp>
#include <iostream>
#include <iterator>
#include <latch>
#include <thread>

namespace ht = ikea::ht;

struct Event {
  std::uint32_t id;
  bool active;
};

int main() {
  // One driver per worker. A producer can submit keys for any owner.
  constexpr unsigned workers = 2;
  ht::table<std::uint32_t, std::uint64_t> counts({.workers = workers});
  constexpr Event events[] = {{7, true}, {9, true}, {7, false}, {7, true}, {5, false}, {7, true}};
  std::array<ht::completion, workers> status;
  std::array<std::exception_ptr, workers> failure;
  std::latch submitted(workers);

  auto run = [&](unsigned i) {
    try {
      auto h = counts.prepare(i, [&, i](ht::completion end) noexcept { status[i] = end; });
      auto add = h.bind(ht::op::modify, [](auto, bool, auto& n) noexcept { ++n; });
      for (auto j = i; j < std::size(events); j += workers)
        if (events[j].active)
          add(events[j].id);
      h.close();
    } catch (...) {
      failure[i] = std::current_exception();
    }
    // Never block here. A peer can need this owner even to finish submitting.
    submitted.count_down();
    while (!submitted.try_wait() || counts.pending())
      counts.progress(i);
  };

  std::thread peer(run, 1);
  run(0);
  peer.join();
  for (unsigned i = 0; i < workers; ++i)
    if (failure[i] || !status[i])
      return 1;

  // With the producers joined, one thread can take turns settling the owners.
  while (!counts.settled())
    for (unsigned i = 0; i < workers; ++i)
      counts.maintain(i);
  if (!counts.freeze())
    return 1;

  ht::completion scanned;
  std::uint64_t total = 0;
  try {
    auto h = counts.prepare([&](ht::completion end) noexcept { scanned = end; });
    auto scan = h.bind(ht::op::scan, [&](auto row) { total += row.value; });
    scan();
    h.close();
  } catch (...) {
    while (counts.pending())
      counts.progress();
    throw;
  }
  while (counts.pending())
    counts.progress();
  if (!scanned || scanned.delivered != 2 || total != 4)
    return 1;
  std::cout << total << " active events for " << counts.size() << " keys\n";
}
