// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <ikea/ht.hpp>
#include <iostream>

namespace ht = ikea::ht;
int main() {
  ht::table<std::uint32_t, std::uint64_t> counts;
  ht::completion status;
  auto h = counts.prepare([&](ht::completion end) noexcept { status = end; });
  auto add = h.bind(ht::op::modify, [](auto, bool, auto& count) noexcept { ++count; });
  const std::uint32_t events[] = {3, 4, 4, 1};
  add(events);
  add(4);
  h.bind(ht::op::get,
         [](auto r) { std::cout << r.key << " occurred " << r.value << " times\n"; })(4);
  h.close();
  while (counts.pending())
    counts.progress();
  return status ? 0 : 1;
}
