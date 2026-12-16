// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <exception>
#include <ikea/ht.hpp>
#include <iostream>

namespace ht = ikea::ht;

int main() {
  ht::table<std::uint32_t, std::uint64_t> counts;
  ht::completion status;
  std::uint64_t answer = 0;
  try {
    auto h = counts.prepare([&](ht::completion end) noexcept { status = end; });
    auto add = h.bind(ht::op::modify, [](auto, bool, auto& count) noexcept { ++count; });
    auto get = h.bind(ht::op::get, [&](auto r) { answer = r.value; });

    const std::uint32_t events[] = {3, 4, 4, 1};
    add(events);
    add(4);
    get(4);
    h.close();
  } catch (const std::exception& e) {
    // Destruction closes the handle. Finish any work already accepted.
    while (counts.pending())
      counts.progress();
    std::cerr << e.what() << '\n';
    return 1;
  }
  while (counts.pending())
    counts.progress();
  if (!status || answer != 3)
    return 1;
  std::cout << "4 occurred " << answer << " times\n";
}
