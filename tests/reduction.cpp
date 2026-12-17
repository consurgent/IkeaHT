// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <ikea/ht.hpp>
#include <numeric>
#include <thread>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;

void grouping() {
  using namespace ht::detail;
  ReadGroup g;
  Word in[wave_limit];
  for (unsigned n = 1; n <= wave_limit; ++n) {
    for (unsigned period : {1u, 2u, 17u, 31u, 255u, 256u}) {
      for (unsigned j = 0; j < n; ++j)
        in[j] = Word(j % period) << 44;  // Identical low tags.
      unsigned k = g.dispersed({in, n});
      for (unsigned j = 0; j < n; ++j)
        CHECK(g.from[j] < k && g.rows.codes[g.from[j]] == in[j]);
      for (unsigned j = 0; j < n; ++j)
        in[j] = (j / period) ^ 19;
      k = g.runs({in, n});
      CHECK(k == (n + period - 1) / period);
      for (unsigned j = 0; j < n; ++j)
        CHECK(g.from[j] == j / period && g.rows.codes[g.from[j]] == in[j]);
    }
  }
}

template <class Submit>
void drive(T& t, Submit submit) {
  std::atomic<bool> stop = false;
  std::vector<std::thread> others;
  others.reserve(t.workers() - 1);
  for (unsigned i = 1; i < t.workers(); ++i)
    others.emplace_back([&, i] {
      while (!stop.load(std::memory_order_acquire))
        if (!t.progress(i))
          std::this_thread::yield();
    });
  unsigned delivered = 0;
  submit(delivered);
  while (t.pending()) {
    unsigned before = delivered;
    if (!t.progress())
      std::this_thread::yield();
    CHECK(delivered - before <= ht::detail::wave_limit);
  }
  stop.store(true, std::memory_order_release);
  for (auto& peer : others)
    peer.join();
}

void ordering(unsigned workers, unsigned rows, bool tight) {
  using namespace ht::detail;
  size_t need = workers * Port::charge(workers, rows, 2, SIZE_MAX);
  T t({.seed = 87,
       .probe_width = 117,
       .workers = workers,
       .box_capacity = rows,
       .credits = 2,
       .transport_budget = tight ? need : size_t{16} << 20});
  constexpr unsigned n = 65536 + 41;
  std::vector<unsigned> keys(n);
  for (unsigned j = 0; j < n; ++j)
    keys[j] = j < n / 2 ? 5 : (j % 3) + 4;
  std::vector<unsigned> seen(n * 2 + 3);
  unsigned completed = 0;
  drive(t, [&](auto& count) {
    auto h = t.prepare([&](ht::completion c) noexcept {
      CHECK(!c && c.callback_error && !c.execution_error);
      CHECK(c.submitted == n * 2 + 3 && c.processed == c.submitted);
      CHECK(c.delivered == n * 2 && count == n * 2);
      ++completed;
    });
    auto set = h.bind(ht::op::set);
    auto get = h.bind(ht::op::get, [&](auto r) {
      CHECK(!seen.at(r.index)++);
      bool again = r.index > n;
      unsigned j = r.index - (again ? n + 3 : 1);
      CHECK(keys.at(j) == r.key);
      CHECK(r.found == (r.key == (again ? 6 : 5)));
      if (r.found)
        CHECK(r.value == (again ? 442 : 771));
      ++count;
      if (r.index == 64)
        throw 1;
    });
    set(5, 771);
    get(keys);
    h.bind(ht::op::erase)(5);
    set(6, 442);
    for (auto k : keys)
      get(k);
    h.close();
  });
  CHECK(completed == 1 && t.size() == 1);
  while (!t.settled())
    for (unsigned w = 0; w < workers; ++w)
      t.maintain(w);
  auto s = t.stats();
  CHECK(s.observations && s.observations < 100);
  if (tight)
    CHECK(!s.avoided && !s.reconstruction_bytes && s.transport_bytes == need);
  else {
    CHECK(s.avoided);
    CHECK(bool(s.reconstruction_bytes) == (workers > 1));
  }
  CHECK(t.freeze(1));
  CHECK(t.stats().retiring_transport_bytes == s.transport_bytes);
  drive(t, [&](auto& count) {
    auto h = t.prepare([&](ht::completion c) noexcept {
      CHECK(c && c.delivered == n && c.processed == n && count == n);
      ++completed;
    });
    h.bind(ht::op::get, [&](auto r) {
      CHECK(keys.at(r.index) == r.key);
      CHECK(r.found == (r.key == 6));
      if (r.found)
        CHECK(r.value == 442);
      ++count;
    })(keys);
  });
  CHECK(completed == 2 && t.stats().avoided > n / 3 && !t.stats().reconstruction_bytes);
}

void backlog() {
  // Many groups must fit in fewer boxes. At exhaustion of reply
  // storage, pass original reads through without waiting for a frame.
  T t({.seed = 495, .workers = 2, .box_capacity = 256, .credits = 2});
  unsigned done = 0;
  unsigned key = 88;
  while (!t.routing()(key))
    ++key;
  std::vector<unsigned> keys(256 * 110 + 31, key);
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.submitted == keys.size() && c.delivered == keys.size());
    CHECK(done == keys.size());
  });
  std::vector<bool> seen(keys.size());
  auto get = h.bind(ht::op::get, [&](auto r) {
    CHECK(!r.found && r.key == key && !seen.at(r.index));
    seen[r.index] = true;
    ++done;
  });
  get(std::span(keys).first(256 * 33));
  CHECK(!done);
  drive(t, [&](auto&) {
    get(std::span(keys).subspan(256 * 33));
    h.close();
  });
  CHECK(done == keys.size() && t.stats().avoided);
}

int main() {
  grouping();
  ordering(1, 128, false);
  ordering(2, 128, true);
  ordering(3, 256, false);
  ordering(3, 73, false);
  backlog();
}
