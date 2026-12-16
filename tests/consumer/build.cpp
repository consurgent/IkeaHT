// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <numeric>
#include <vector>

#include "../check.hpp"
#include "index.hpp"

ht::handle<unsigned, unsigned> build(Index& t, bool& finished) {
  std::vector<unsigned> keys(rows), values(rows, 1);
  std::iota(keys.begin(), keys.end(), 0u);
  auto h = t.prepare([&finished](ht::completion c) noexcept {
    CHECK(c && c.submitted == rows && c.processed == rows && !finished);
    finished = true;
  });
  h.bind(ht::op::set)(keys, values);
  return h;
}

void verify(Index& t) {
  unsigned visited = 0;
  auto h = t.prepare(
      1, [&](ht::completion c) noexcept { CHECK(c && c.delivered == rows && c.submitted == 1); });
  h.bind(ht::op::scan, [&](auto r) {
    CHECK(r.key < rows && r.value == (r.key == 0 ? 3u : 1u));
    ++visited;
  })();
  h.close();
  while (t.pending())
    t.progress(1);
  CHECK(visited == rows);
}
