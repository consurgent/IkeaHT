// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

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
