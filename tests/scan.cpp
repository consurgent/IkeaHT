// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <ikea/ht.hpp>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "check.hpp"
namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;

void walk(unsigned n, unsigned width, bool frozen) {
  T t({.initial_capacity = n, .seed = 10345, .probe_width = width});
  auto fill = t.prepare([](ht::completion c) noexcept { CHECK(c); });
  auto set = fill.bind(ht::op::set);
  std::vector<unsigned> keys(n), values(n);
  for (unsigned i = 0; i < n; ++i) {
    keys[i] = i;
    values[i] = i % 123;
    if (i > 300 && i % 10 == 0)
      values[i] = ~i;
  }
  set(keys, values);
  fill.close();
  while (t.pending())
    t.progress();
  if (frozen) {
    while (t.maintain()) {}
    CHECK(t.freeze());
  }
  std::vector<unsigned> visits(n);
  ht::completion end;
  auto h = t.prepare([&](ht::completion c) noexcept { end = c; });
  auto get = h.bind(ht::op::get, [](auto r) { CHECK(!r.found && !r.index); });
  get(n);
  unsigned rows = 0;
  auto scan = h.bind(ht::op::scan, [&](auto r) {
    CHECK(r.index == 1 && r.found && r.key < n && r.value == values[r.key]);
    CHECK(++visits[r.key] == 1);
    if (++rows == 50)
      throw std::runtime_error("row");
  });
  CHECK(scan() == 1);
  h.close();
  CHECK(rows == 0);
  while (t.pending()) {
    auto previous = rows;
    CHECK(t.progress());
    CHECK(rows - previous <= width);
  }
  CHECK(end.submitted == 2 && end.processed == 2 && end.delivered == n + 1);
  CHECK(!end.execution_error && !end.scan_interrupted);
  CHECK(bool(end.callback_error) == (n >= 50));
  CHECK(rows == n);
}

void interruption() {
  ht::table<unsigned> t({.probe_width = 16});
  std::vector<unsigned> ids(18000);
  std::iota(ids.begin(), ids.end(), 0);
  ht::completion end;
  unsigned rows = 0;
  auto read = t.prepare([&](ht::completion c) noexcept { end = c; });
  auto put = read.bind(ht::op::set);
  put(ids);
  auto scan = read.bind(ht::op::scan, [&](ht::result<unsigned> r) {
    CHECK(r.index == ids.size() && r.found);
    ++rows;
  });
  scan();
  read.close();
  CHECK(t.progress() && t.pending());
  auto prefix = rows;
  CHECK(prefix == 16);
  auto other = t.prepare([](auto c) noexcept { CHECK(c); });
  other.bind(ht::op::erase)(3);
  other.close();
  while (t.pending())
    t.progress();
  CHECK(!end && end.scan_interrupted && rows == prefix && end.delivered == prefix);
  CHECK(end.processed == ids.size() && end.submitted == ids.size() + 1);
  CHECK(t.size() == ids.size() - 1);
}

void same_session() {
  ht::table<unsigned> t({.probe_width = 1});
  auto h = t.prepare(
      [](ht::completion c) noexcept { CHECK(c && c.processed == 6 && c.delivered == 5); });
  std::vector<unsigned> ids = {8, 6, 9};
  h.bind(ht::op::set)(ids);
  auto all = h.bind(ht::op::scan, [](auto r) {
    CHECK((r.index == 3 || r.index == 5) && r.found);
    if (r.index == 5)
      CHECK(r.key != 6);
  });
  all();
  h.bind(ht::op::erase)(6);
  all();
  h.close();
  while (t.pending())
    t.progress();
}
int main() {
  walk(0, 3, true);
  walk(20, 1, false);
  walk(37428, 73, false);
  walk(94021, 256, true);
  interruption();
  same_session();
}
