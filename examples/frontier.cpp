// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <ikea/ht.hpp>
#include <iostream>
#include <vector>

namespace ht = ikea::ht;
using Vertex = std::uint64_t;

// A layered graph with sparse external IDs, shared children and cycles.
// Replace this generator with a walk through the current adjacency list.
constexpr unsigned width = 4096;
constexpr Vertex stride = 1'000'000'007;
template <class Visit>
void neighbors(Vertex vertex, Visit visit) {
  auto n = vertex / stride;
  if (n == 0) {
    for (unsigned i = 1; i <= width; ++i)
      visit(i * stride);
  } else if (n <= width) {
    visit((width + n) * stride);
    visit((width + 1 + n % width) * stride);
  } else {
    visit(Vertex{0});
  }
}

int main() {
  ht::table<Vertex> seen;
  std::vector<Vertex> frontier, next;
  unsigned levels = 0;
  do {
    // An insertion reports prior membership. Only the first arrival
    // at a vertex contributes to the next breadth-first layer.
    auto h = seen.prepare();
    auto discover = h.bind(ht::op::set, [&](auto r) {
      if (!r.found)
        next.push_back(r.key);
    });
    if (frontier.empty())
      discover(0);
    for (auto v : frontier)
      neighbors(v, discover);
    h.close();
    while (seen.pending())
      seen.progress();
    if (!h.outcome())
      return 1;

    frontier.swap(next);
    next.clear();
    if (!frontier.empty()) {
      std::cout << "Vertices at distance " << levels << " = " << frontier.size() << '\n';
      ++levels;
    }
  } while (!frontier.empty());
  return levels == 3 && seen.size() == 1 + 2 * width ? 0 : 1;
}
