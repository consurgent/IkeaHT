// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <future>
#include <ikea/ht.hpp>
#include <iostream>

#include "drivers.hpp"

namespace ht = ikea::ht;
using Id = std::uint32_t;
using Count = std::uint64_t;

int main() {
  // Both workers can receive events for the same customer.
  constexpr unsigned workers = 2;
  const Id events[] = {7, 9, 7, 23, 9, 7, 23, 7};
  const auto ids = ht::span<const Id>(events);
  ht::config options;
  options.initial_capacity = ids.size();
  options.workers = workers;
  ht::table<Id, Count> counts(options);

  // Each driver submits its part and serves its peers through completion.
  auto results = example::drive(counts, [&](unsigned i, auto& h, const auto&) {
    auto add = h.bind(ht::op::modify, [](Id, bool, Count& n) noexcept { ++n; });
    auto first = i * ids.size() / workers;
    auto last = (i + 1) * ids.size() / workers;
    add(ids.subspan(first, last - first));
  });
  for (const auto& result : results)
    if (!result)
      return 1;

  // The drivers have joined. Finish any outstanding storage work.
  while (!counts.settled())
    for (unsigned i = 0; i < workers; ++i)
      counts.maintain(i);
  if (!counts.freeze(workers))
    return 1;

  // Tag two independent reports with the same customer counts.
  const Id reports[workers][3] = {{23, 7, 99}, {9, 7, 23}};
  std::array<Count, 3> answers[workers]{};
  auto probe = [&](unsigned i) {
    auto h = counts.prepare(i);
    auto get = h.bind(ht::op::get, [&](auto r) { answers[i][r.index] = r.found ? r.value : 0; });
    get(reports[i]);
    h.close();
    while (!h.done())
      counts.progress(i);
    return h.outcome();
  };
  auto second = std::async(std::launch::async, probe, 1);
  auto a = probe(0);
  auto b = second.get();
  if (!a || !b || answers[0] != std::array<Count, 3>{2, 4, 0} ||
      answers[1] != std::array<Count, 3>{2, 4, 2})
    return 1;
  std::cout << "Both reports show " << answers[0][1] << " events for customer 7\n";

  // Another batch of events arrives. Return to one mutable worker.
  while (!counts.settled())
    counts.maintain(0);
  if (!counts.unfreeze())
    return 1;
  auto h = counts.prepare();
  auto add = h.bind(ht::op::modify, [](Id, bool, Count& n) noexcept { ++n; });
  Count updated = 0;
  auto get = h.bind(ht::op::get, [&](auto r) { updated = r.value; });
  add(7);
  get(7);
  h.close();
  while (counts.pending())
    counts.progress();
  return h.outcome() && updated == 5 ? 0 : 1;
}
