// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <ikea/ht.hpp>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <vector>

#include "check.hpp"
#include "violation.hpp"

namespace ht = ikea::ht;
template <class F>
void rejects(F f) {
  bool threw = false;
  try {
    f();
  } catch (const std::logic_error&) {
    threw = true;
  }
  CHECK(threw);
}
int main(int argc, char** argv) {
  if (argc == 2)
    test::mistake = argv[1];
  constexpr unsigned size = 75461, n = 6;
  std::vector<unsigned> keys(size), values(size);
  std::iota(keys.begin(), keys.end(), 1u);
  for (auto k : keys)
    values[k - 1] = k % 997 == 0 ? ~0u : k * 3;
  ht::table<unsigned, unsigned> t({.initial_capacity = size, .seed = 184408});
  rejects([&] { (void)t.freeze(0); });
  rejects([&] { t.prepare(1, [](ht::completion) noexcept {}); });
  CHECK(!t.pending() && !t.frozen() && t.workers() == 1);
  auto h = t.prepare([](ht::completion c) noexcept { CHECK(c && c.submitted == size); });
  auto set = h.bind(ht::op::set);
  set(keys, values);
  CHECK(!t.freeze(n));
  h.close();
  CHECK(!t.freeze(n));
  while (t.pending())
    t.progress();
  if (!t.settled())
    CHECK(!t.freeze(n));
  while (t.maintain()) {}
  CHECK(t.settled());
  auto before = t.stats();
  CHECK(t.freeze(n) && t.freeze(n) && !t.freeze(1));
  CHECK(t.frozen() && t.workers() == n);
  auto after = t.stats();
  CHECK(before.storage_bytes == after.storage_bytes && after.worker_bytes > before.worker_bytes);
  CHECK(set.closed());
  test::violate("old-binding", [&] { set(0, 7); });
  std::vector<std::thread> threads;
  for (unsigned i = 0; i < n; ++i)
    threads.emplace_back([&, i] {
      for (unsigned round = 0; round < 6; ++round) {
        bool completed = false;
        unsigned callbacks = 0;
        auto r = t.prepare(i, [&](ht::completion c) noexcept {
          CHECK(!completed && c && c.submitted == size + 1 && c.delivered == size + 1);
          completed = true;
        });
        rejects([&] { r.bind(ht::op::set); });
        rejects([&] { r.bind(ht::op::erase); });
        auto get = r.bind(ht::op::get, [&](auto row) {
          CHECK(row.key == row.index);
          CHECK(row.found == (row.key != 0) &&
                row.value == (row.found ? values.at(row.key - 1) : 0));
          ++callbacks;
        });
        get(0);
        get(keys);
        r.close();
        while (!completed)
          t.progress(i);
        CHECK(callbacks == size + 1 && !t.progress(i));
      }
    });
  for (auto& thread : threads)
    thread.join();
  CHECK(t.size() == size && !t.pending());
  CHECK(test::mistake.empty());
}
