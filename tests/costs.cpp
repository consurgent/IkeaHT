// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// What the library promises not to spend. A table that repacks forever, a
// pause that grows with the data and a merge that never happens all give
// correct answers. Count the work instead of timing it.

#include <ikea/ht.hpp>
#include <numeric>
#include <random>
#include <utility>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using ht::detail::Word;
using T = ht::table<Word, Word>;

void settle(T& t) {
  while (!t.settled())
    for (unsigned w = 0; w < t.workers(); ++w)
      t.maintain(w);
}
void finish(T& t, ht::handle<Word, Word>& h) {
  h.close();
  while (t.pending())
    for (unsigned w = 0; w < t.workers(); ++w)
      t.progress(w);
  CHECK(h.outcome());
}

// Grow from nothing, or fill a reservation, with values of several shapes.
// Beyond the growth steps themselves the table repacks at most once. Each
// wave moves a bounded number of records and few of them ever overflow.
void growth() {
  constexpr unsigned wave = 256, n = 400000;
  struct Column {
    unsigned width;  // The bytes a value field has to spend.
    Word (*value)(Word row, Word noise);
  };
  const Column columns[] = {
      {3, [](Word i, Word) { return i; }},
      {4, [](Word i, Word x) { return (Word(1) << 60) + i * 1000 + x % 1000; }},
      {3, [](Word, Word x) { return x % n; }},
      {8, [](Word, Word x) { return x; }},
      {1, [](Word, Word x) { return x % 5000 ? 7 : x; }},                    // Rare exceptions.
      {6, [](Word i, Word x) { return i < 512 ? 1 : (Word(1) << 40) + x; }}  // A false start.
  };
  std::mt19937_64 random(4);
  for (auto [reserved, workers] : {std::pair(false, 1u), {true, 1u}, {false, 3u}})
    for (auto& column : columns) {
      ht::config options;
      options.initial_capacity = reserved ? n : 0;
      options.seed = 53;
      options.workers = workers;
      T t(options);
      unsigned migrations = 0, steps = 0;
      auto before = t.stats();
      for (Word row = 0; row < n; row += wave) {
        std::vector<Word> keys(wave), values(wave);
        for (unsigned i = 0; i < wave; ++i) {
          keys[i] = row + i;
          values[i] = column.value(row + i, random() >> (column.width == 6 ? 40 : 0));
        }
        auto h = t.prepare();
        h.bind(ht::op::set)(keys, values);
        finish(t, h);
        auto s = t.stats();
        CHECK(s.overflow_entries < 4096 + t.size() / 50);
        if (s.migrating && before.migrating && s.source_entries < before.source_entries)
          CHECK(before.source_entries - s.source_entries < workers * 170 * 26);
        migrations += s.migrating && !before.migrating;
        steps += before.regions && (s.regions != before.regions || s.half != before.half);
        before = s;
      }
      settle(t);
      auto s = t.stats();
      CHECK(migrations <= steps + 1 && (!reserved || !steps));
      CHECK(s.key_bytes == 0 && s.value_bytes >= column.width &&
            s.value_bytes <= column.width + (column.width > 1));
      CHECK(s.bytes() < t.size() * (3 + s.value_bytes) * 2);
    }
}

// One call to progress serves a bounded number of rows and finishes at
// most one handle, even with a scan and a queued tail on the same worker.
void turns() {
  constexpr unsigned width = 16, rows = 5000;
  ht::config options;
  options.probe_width = width;
  T t(options);
  auto fill = t.prepare();
  auto set = fill.bind(ht::op::set);
  for (unsigned i = 0; i < rows; ++i)
    set(i, i);
  finish(t, fill);
  unsigned seen = 0;
  auto walk = t.prepare(), read = t.prepare();
  walk.bind(ht::op::scan, [&](auto) { ++seen; })();
  auto get = read.bind(ht::op::get, [&](auto) { ++seen; });
  for (unsigned i = 1; i < width; ++i)
    get(i);
  walk.close();
  read.close();
  while (t.pending()) {
    auto before = seen, open = unsigned(t.pending());
    CHECK(t.progress());
    CHECK(seen - before < 2 * width && open - t.pending() <= 1);
  }
  CHECK(seen == rows + width - 1);
}

// Transport stays inside its budget however much is sent, and changing a
// team moves no entries. Closing publishes a partial box, so one turn from
// each side is enough to finish.
void teams() {
  for (std::size_t budget : {std::size_t(1) << 20, std::size_t(16) << 20}) {
    ht::config options;
    options.initial_capacity = 200000;
    options.seed = 7;
    options.workers = 3;
    options.transport_budget = budget;
    T t(options);
    const auto before = t.stats();
    CHECK(before.transport_bytes && before.transport_bytes <= budget);
    auto h = t.prepare();
    auto set = h.bind(ht::op::set);
    for (Word i = 0; i < 100000;)
      for (unsigned end = 128; end--; ++i) {
        set(i, i);
        if (!end)
          for (unsigned w = 1; w < 3; ++w)
            t.progress(w);
      }
    finish(t, h);
    settle(t);
    auto s = t.stats();
    CHECK(s.transport_bytes == before.transport_bytes);
    CHECK(s.boxes >= 2 * 100000 / 3 / 128 && s.boxes < 5000);
    for (unsigned team : {2u, 1u, 3u}) {
      CHECK(t.resize_shards(team));
      CHECK((t.stats().transport_bytes != 0) == (team > 1));
      settle(t);
      CHECK(t.stats().storage_bytes == s.storage_bytes && !t.stats().retiring_transport_bytes);
    }
    CHECK(t.freeze(2) && t.stats().retiring_transport_bytes);
    settle(t);
    CHECK(t.stats().storage_bytes == s.storage_bytes && !t.stats().transport_bytes);
  }
  ht::config options;
  options.seed = 7;
  options.workers = 2;
  T t(options);
  Word far = 0;
  while (t.routing()(far) != 1)
    ++far;
  auto h = t.prepare();
  h.bind(ht::op::set)(far, 1);
  h.close();
  CHECK(!t.progress(0) && t.progress(1) && t.progress(0) && h.done());
}

// A team can change while records move. The new owners take over the rest,
// so the move still ends in a bounded number of steps and loses nothing.
void handovers() {
  constexpr unsigned wave = 256, waves = 1500;
  ht::config options;
  options.seed = 5;
  T t(options);
  unsigned crossings = 0, found = 0;
  std::vector<Word> keys(wave);
  for (unsigned row = 0; row < waves; ++row) {
    std::iota(keys.begin(), keys.end(), Word(row) * wave);
    auto h = t.prepare();
    h.bind(ht::op::set)(keys, keys);
    finish(t, h);
    const auto s = t.stats();
    if (s.migrating && t.resize_shards(1 + crossings % std::min(4u, t.max_shards()))) {
      CHECK(t.stats().source_entries == s.source_entries);
      ++crossings;
    }
  }
  CHECK(crossings > 100);
  for (unsigned steps = 0; !t.settled(); ++steps) {
    CHECK(steps < 4000);
    t.maintain(steps % t.workers());
  }
  auto h = t.prepare();
  h.bind(ht::op::scan, [&](auto r) { found += r.key == r.value; })();
  finish(t, h);
  CHECK(found == waves * wave && found == t.size());
}

// Repeated reads share lookups wherever they run. Looking for repeats in
// a column without any costs a few samples and no memory.
void merging() {
  constexpr unsigned n = 1 << 16;
  std::mt19937_64 random(9);
  std::vector<Word> repeated, distinct;
  for (unsigned i = 0; i < n; ++i) {
    repeated.push_back(i < n / 2 ? 5 : random() % 3);
    distinct.push_back(random());
  }
  for (unsigned workers : {1u, 2u})
    for (bool frozen : {false, true})
      for (auto* column : {&distinct, &repeated}) {
        ht::config options;
        options.seed = 87;
        options.workers = workers;
        T t(options);
        CHECK(!frozen || t.freeze(workers));
        auto h = t.prepare();
        auto get = h.bind(ht::op::get, [](auto) {});
        for (unsigned i = 0; i < n; i += 256) {
          get(ht::span<const Word>(*column).subspan(i, 256));
          for (unsigned w = 1; w < workers; ++w)
            t.progress(w);
        }
        finish(t, h);
        auto s = t.stats();
        CHECK(s.observations && s.observations < 10);
        CHECK(column == &repeated ? s.avoided > n * 3 / 4 && s.avoided < n : s.avoided < 10);
        CHECK(column == &repeated || !s.reconstruction_bytes);
      }
}

int main() {
  growth();
  turns();
  teams();
  handovers();
  merging();
}
