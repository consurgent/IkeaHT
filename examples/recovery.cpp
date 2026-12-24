// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include <exception>
#include <ikea/ht.hpp>
#include <iostream>
#include <stdexcept>

#include "drivers.hpp"

namespace ht = ikea::ht;
struct InputLost {};

// Build into a fresh table for each attempt. Increments are not idempotent.
unsigned build(bool interrupted) {
  constexpr unsigned events[2][4] = {{7, 7, 9, 23}, {7, 9, 23, 7}};
  ht::config options;
  options.workers = 2;
  ht::table<unsigned, unsigned> counts(options);
  auto results = example::drive(counts, [&](unsigned i, auto& h, const auto& stop) {
    auto add = h.bind(ht::op::modify, [](auto, bool, unsigned& n) noexcept { ++n; });
    for (std::size_t j = 0; j < 4 && !stop; ++j) {
      if (interrupted && i == 1 && j == 2)
        throw InputLost{};  // A read failed after we submitted two events.
      add(events[i][j]);
    }
  });

  // drive closes and drains all producers before rethrowing InputLost.
  // If it returned, check for failures of the submitted work as well.
  for (const auto& result : results) {
    if (result.execution_error)
      std::rethrow_exception(result.execution_error);
    if (!result)
      throw std::runtime_error("incomplete count");
  }

  // With the producers joined, let a single driver check the result.
  if (!counts.resize_shards(1))
    throw std::runtime_error("cannot switch to one owner");
  unsigned count = 0;
  auto h = counts.prepare();
  auto get = h.bind(ht::op::get, [&](auto r) { count = r.value; });
  get(7);
  h.close();
  while (counts.pending())
    counts.progress();
  if (!h.outcome())
    throw std::runtime_error("incomplete lookup");
  return count;
}

int main() {
  try {
    build(true);
    return 1;
  } catch (const InputLost&) {
    // Restore the input before starting over. No partial counts escaped.
    auto count = build(false);
    std::cout << "Recovered " << count << " events for customer 7\n";
    return count == 4 ? 0 : 1;
  }
}
