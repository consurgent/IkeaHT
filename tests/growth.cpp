// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <ikea/ht.hpp>
#include <numeric>
#include <random>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using Word = std::uint64_t;
using T = ht::table<Word, Word>;
static void drain(T& t) {
  while (t.pending())
    t.progress();
}

static void compare(T& t, const std::vector<Word>& expected) {
  std::vector<bool> visited(expected.size());
  size_t rows = 0;
  auto h = t.prepare([&](ht::completion s) noexcept { CHECK(s && s.delivered == rows); });
  h.bind(ht::op::scan, [&](auto r) {
    CHECK(r.key < visited.size() && !visited[r.key] && r.value == expected[r.key] && r.value);
    visited[r.key] = true;
    ++rows;
  })();
  h.close();
  drain(t);
  for (unsigned i = 0; i < expected.size(); ++i)
    CHECK(visited[i] == bool(expected[i]));
  CHECK(rows == t.size());
}

void growing() {
  T t({.seed = 69});
  std::mt19937_64 random(12);
  std::vector<Word> expected;
  for (unsigned step = 0; step < 7; ++step) {
    auto half = t.stats().half;
    size_t groups = step ? t.stats().capacity / 32 : 1024;
    auto target = groups * 26 + 1;
    auto n = target - t.size(), offset = expected.size();
    std::vector<Word> keys(n);
    std::iota(keys.begin(), keys.end(), Word(offset));
    for (auto k : keys)
      expected.push_back(k % 224 + 1);
    auto insert = t.prepare([](auto c) noexcept { CHECK(c); });
    insert.bind(ht::op::set)(keys, std::span(expected).subspan(offset));
    insert.close();
    drain(t);
    auto info = t.stats();
    CHECK(t.size() == target && info.migrating && half != info.half && !t.freeze());
    CHECK(info.source_entries == target);
    CHECK(t.maintain());
    compare(t, expected);
    size_t rounds = 0;
    while (!t.settled()) {
      std::vector<Word> queries(71), before;
      for (auto& k : queries)
        k = random() % expected.size();
      if (++rounds % 3) {
        auto h = t.prepare([](auto c) noexcept { CHECK(c); });
        auto get = h.bind(ht::op::get, [&](auto r) {
          CHECK(r.key == queries[r.index] && r.value == expected[r.key] &&
                r.found == bool(r.value));
        });
        get(queries);
        h.close();
        drain(t);
      } else {
        for (auto k : queries) {
          before.push_back(expected[k]);
          if (k % 11 == 0)
            expected[k] = 0;
          else if (k % 61 == 0)
            expected[k] = ~k;
          else
            expected[k] = 1 + (expected[k] % 233);
        }
        auto h = t.prepare([](auto c) noexcept { CHECK(c); });
        auto mutate = h.bind(
            ht::op::modify,
            [](Word k, bool, Word& v) noexcept {
              v = k % 61 == 0 ? ~k : 1 + v % 233;
              return k % 11 == 0 ? ht::modify_action::erase : ht::modify_action::keep;
            },
            [&](auto r) { CHECK(r.value == before[r.index] && r.found == bool(r.value)); });
        mutate(queries);
        h.close();
        drain(t);
      }
      CHECK(rounds < groups);
    }
    compare(t, expected);
    CHECK(t.stats().value_bytes == 1);
  }
}

// A sparse generation has little to move, however many buckets it has.
// Fields that prove too narrow at the start must not slow the whole build.
void early() {
  constexpr unsigned n = 400000, wave = 256;
  T t({.initial_capacity = n, .seed = 53});
  std::vector<Word> keys(wave), values(wave);
  unsigned rows = 0, moving = 0;
  while (rows < n / 4) {
    for (unsigned i = 0; i < wave; ++i, ++rows) {
      keys[i] = rows;
      values[i] = rows < 2 * wave ? 1 : Word(1) << 40 | rows;
    }
    auto h = t.prepare([](auto c) noexcept { CHECK(c); });
    h.bind(ht::op::set)(keys, values);
    h.close();
    drain(t);
    moving += !t.settled();
  }
  auto s = t.stats();
  CHECK(s.value_bytes > 1 && s.value_outliers <= rows / 24);
  // One wave moves the records of a whole region.
  CHECK(t.settled() && moving && moving <= 2 * s.regions);
  auto h = t.prepare([](auto c) noexcept { CHECK(c && c.delivered == n / 4); });
  auto get = h.bind(ht::op::get, [](auto r) {
    CHECK(r.found && r.value == (r.key < 2 * wave ? 1 : Word(1) << 40 | r.key));
  });
  for (Word k = 0; k < n / 4; ++k)
    get(k);
  h.close();
  drain(t);
}

void rare() {
  T t({.seed = 881});
  std::vector<Word> keys(50000), v(keys.size(), 17);
  std::iota(keys.begin(), keys.end(), 0);
  auto h = t.prepare([](auto c) noexcept { CHECK(c); });
  auto set = h.bind(ht::op::set);
  set(keys, v);
  h.close();
  drain(t);
  while (t.maintain()) {}
  auto active = t.prepare([](ht::completion c) noexcept { CHECK(c); });
  auto update = active.bind(ht::op::set);
  for (unsigned i = 0; i < 20000; ++i)
    update(0, ~Word(i));
  for (unsigned i = 1; i < 5000; ++i)
    update(i, 500);
  active.close();
  drain(t);
  while (t.maintain()) {}
  CHECK(t.stats().value_bytes == 2 && t.stats().value_outliers == 1);
  v.front() = ~Word(19999);
  std::fill(v.begin() + 1, v.begin() + 5000, 500);
  compare(t, v);
}

// The same small set of rows can exceed both intervals. A migration
// to absorb only the last few exceptions would charge every front slot.
void stopped_replacements(unsigned bit) {
  constexpr unsigned budget = 1024, n = 24 * budget, tail = 960;
  T t({.initial_capacity = n, .seed = 227});
  std::vector<Word> keys(n), values(n, 5);
  std::iota(keys.begin(), keys.end(), 0);
  auto finish = [](ht::completion c) noexcept { CHECK(c); };
  auto put = t.prepare(finish);
  put.bind(ht::op::set)(keys, values);
  put.close();
  drain(t);
  auto replace = [&](unsigned first, unsigned end) {
    auto h = t.prepare(finish);
    auto erase = h.bind(ht::op::erase);
    auto set = h.bind(ht::op::set);
    for (unsigned i = first; i < end; ++i) {
      erase(keys[i]);
      values[i] = (Word{1} << (i < tail ? 28 : bit)) + i;
      keys[i] |= values[i] << 24;
      set(keys[i], values[i]);
    }
    h.close();
    drain(t);
    while (t.maintain()) {}
    CHECK(t.settled() && t.size() == n);
    return t.stats();
  };
  auto stopped = replace(0, budget + 1);
  CHECK(stopped.key_bytes == 0 && stopped.value_bytes == 1);
  CHECK(stopped.key_outliers == budget + 1 && stopped.value_outliers == budget + 1);
  // The continued stream now repays three bytes in each field. Keep
  // the four-byte tail in overflow even near the top of that interval.
  auto steady = replace(budget + 1, tail + budget);
  CHECK(steady.key_bytes == 3 && steady.value_bytes == 3);
  CHECK(steady.key_outliers == tail && steady.value_outliers == tail);
  auto read = t.prepare([](ht::completion c) noexcept { CHECK(c && c.delivered == n); });
  read.bind(ht::op::get, [&](auto r) {
    CHECK(r.found && r.key == keys[r.index] && r.value == values[r.index]);
  })(keys);
  read.close();
  drain(t);
}
int main() {
  growing();
  early();
  rare();
  stopped_replacements(17);
  stopped_replacements(23);
}
