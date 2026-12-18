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

  rejects([&] { (void)t.unfreeze(0); });
  CHECK(!t.unfreeze(t.max_shards() + 1));
  auto last = t.prepare(n - 1);
  auto get =
      last.bind(ht::op::get, [&](auto r) { CHECK(r.value == values.back() && !t.unfreeze()); });
  CHECK(!t.unfreeze());
  get(size);
  last.close();
  CHECK(!t.unfreeze());
  while (!last.done())
    t.progress(n - 1);
  CHECK(t.unfreeze(2) && !t.frozen() && t.workers() == 2);
  CHECK(last.outcome() && last.outcome().delivered == 1 && get.closed());
  CHECK(t.stats().storage_bytes == before.storage_bytes && t.stats().transport_bytes);
  CHECK(!t.unfreeze(2));
  auto write = t.prepare(1 - t.routing()(size));
  write.bind(ht::op::set)(size, 17);
  write.close();
  while (t.pending()) {
    t.progress(0);
    t.progress(1);
  }
  CHECK(write.outcome() && t.freeze(2));
  // The retired lanes still occupy the transport budget. An equal
  // count of readers and writers does not make the team reusable.
  CHECK(!t.unfreeze(2) && t.stats().retiring_transport_bytes);
  while (t.maintain()) {}
  CHECK(t.unfreeze(2) && t.stats().transport_bytes);
  auto check = t.prepare();
  check.bind(ht::op::get, [](auto row) { CHECK(row.found && row.value == 17); })(size);
  check.close();
  while (t.pending()) {
    t.progress(0);
    t.progress(1);
  }
  CHECK(check.outcome() && check.outcome().delivered == 1);

  ht::table<unsigned> empty({.transport_budget = 0});
  CHECK(empty.freeze(3));
  rejects([&] { (void)empty.unfreeze(2); });
  CHECK(empty.frozen() && empty.workers() == 3 && empty.unfreeze());
  CHECK(!empty.size() && empty.workers() == 1 && !empty.frozen());
  CHECK(test::mistake.empty());
}
