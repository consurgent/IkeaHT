// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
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

// A producer's tail and a different handle's scan share scratch. Both
// visitors may close their handles on the same turn. Delivery must keep
// both callables alive until their last result.
void interleaved(bool frozen) {
  constexpr unsigned width = 4;
  ht::table<unsigned> t({.seed = 99, .probe_width = width});
  std::vector<unsigned> keys(2048);
  std::iota(keys.begin(), keys.end(), 0);
  auto fill = t.prepare([](auto c) noexcept { CHECK(c); });
  fill.bind(ht::op::set)(keys);
  fill.close();
  while (t.pending())
    t.progress();
  if (frozen)
    CHECK(t.freeze());

  unsigned scans = 0, gets = 0, finishes = 0;
  std::vector<bool> visited(keys.size());
  auto reader = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.processed == 1 && c.delivered == keys.size());
    ++finishes;
  });
  reader.bind(ht::op::scan, [&](auto r) {
    if (!scans++)
      reader.close();
    CHECK(r.index == 0 && r.found && r.key < keys.size() && !visited[r.key]);
    visited[r.key] = true;
  })();
  auto lookup = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.processed == width - 1 && c.delivered == width - 1);
    ++finishes;
  });
  auto get = lookup.bind(ht::op::get, [&](auto r) {
    if (!gets++)
      lookup.close();
    CHECK(r.index < width - 1 && r.key == keys.size() + r.index && !r.found);
  });
  for (unsigned i = 0; i < width - 1; ++i)
    get(unsigned(keys.size()) + i);
  CHECK(!gets && !scans);
  while (t.pending()) {
    auto before = scans + gets, done = finishes;
    CHECK(t.progress());
    CHECK(scans + gets - before <= 2 * width - 1 && finishes - done <= 1);
  }
  CHECK(scans == keys.size() && gets == width - 1 && finishes == 2);
}

// Handoff while both generations are live. The first traversal has
// already yielded when the other producer edits one owner's records.
// The other fragment can finish, but the scan as a whole cannot count
// as processed. A fresh traversal still sees each live entry once.
void team_interruption() {
  using ht::detail::Layout;
  constexpr unsigned n = 2 * Layout::regular * Layout::target + 1;
  ht::table<unsigned> t(
      {.initial_capacity = 40000, .seed = 143, .probe_width = 13, .box_capacity = 7, .credits = 2});
  std::vector<unsigned> keys(n);
  std::iota(keys.begin(), keys.end(), 0);
  auto fill = t.prepare([](auto c) noexcept { CHECK(c); });
  fill.bind(ht::op::set)(keys);
  fill.close();
  while (t.pending())
    t.progress();
  CHECK(t.stats().migrating && t.resize_shards(2));

  auto turn = [&] {
    t.progress(0);
    t.progress(1);
  };
  unsigned rows = 0;
  ht::completion first;
  auto reader = t.prepare([&](auto c) noexcept { first = c; });
  reader.bind(ht::op::scan, [&](auto r) {
    CHECK(!r.index && r.found);
    ++rows;
  })();
  reader.close();
  do {
    turn();
    CHECK(!t.maintain(0) && !t.maintain(1));
  } while (!rows);
  auto writer = t.prepare(1, [](auto c) noexcept { CHECK(c && c.processed == 1); });
  writer.bind(ht::op::erase)(3);
  writer.close();
  while (t.pending())
    turn();
  CHECK(!first && first.scan_interrupted && first.submitted == 1 && first.processed == 0);
  CHECK(rows && rows < n && first.delivered == rows);

  std::vector<bool> seen(n);
  auto retry =
      t.prepare([](auto c) noexcept { CHECK(c && c.processed == 1 && c.delivered == n - 1); });
  retry.bind(ht::op::scan, [&](auto r) {
    CHECK(r.key < n && r.key != 3 && !seen[r.key]);
    seen[r.key] = true;
  })();
  retry.close();
  while (t.pending())
    turn();
  while (!t.settled()) {
    t.maintain(0);
    t.maintain(1);
  }
  CHECK(t.freeze());
}

// A producer may receive an interruption and a requested stop in
// either order. The interrupted owner must run after it has yielded.
// The other owner keeps a healthy cursor and supplies the stopping row.
void stop_and_interrupt(unsigned stop_after) {
  constexpr unsigned n = 8192;
  ht::table<unsigned> t(
      {.initial_capacity = 48000, .seed = 143, .probe_width = 1, .box_capacity = 1, .credits = 2});
  std::vector<unsigned> keys(n);
  std::iota(keys.begin(), keys.end(), 0);
  auto fill = t.prepare();
  fill.bind(ht::op::set)(keys);
  fill.close();
  while (t.pending())
    t.progress();
  CHECK(fill.outcome() && t.resize_shards(2));
  auto route = t.routing();
  auto h = t.prepare();
  auto writer = t.prepare(1);
  auto erase = writer.bind(ht::op::erase);
  auto restore = h.bind(ht::op::set);
  unsigned victim = n, visits = 0, healthy = 0;
  bool stopped = false;
  std::vector<bool> seen(n);
  auto scan = h.bind(ht::op::scan, [&](auto row) {
    if (row.index == 2) {
      CHECK(row.key < n && !seen[row.key]);
      seen[row.key] = true;
    } else {
      CHECK(row.index == 0 && !stopped);
      ++visits;
      if (route(row.key))
        victim = row.key;
      else if (victim != n && ++healthy == stop_after) {
        stopped = true;
        return ht::scan_action::stop;
      }
    }
    return ht::scan_action::next;
  });
  CHECK(scan() == 0);
  for (unsigned turns = 0; turns < 100; ++turns) {
    if (victim != n)
      break;
    t.progress(1);
    t.progress(0);
  }
  CHECK(victim < n);
  // The full one-row wave edits owner 1 before its next fragment.
  erase(victim);
  writer.close();
  for (unsigned turns = 0; !writer.done(); ++turns) {
    CHECK(turns < 100);
    t.progress(1);
  }
  CHECK(writer.outcome());
  for (unsigned turns = 0;; ++turns) {
    CHECK(turns < 100);
    bool work = t.progress(0);
    if (!t.progress(1) && !work)
      break;
  }
  CHECK(stopped && restore(victim) == 1 && scan() == 2);
  h.close();
  while (t.pending()) {
    t.progress(0);
    t.progress(1);
  }
  const auto& c = h.outcome();
  CHECK(!c && c.scan_stopped && c.scan_interrupted);
  CHECK(c.submitted == 3 && c.processed == 2 && c.delivered == visits + n);
  CHECK(std::ranges::all_of(seen, [](bool hit) { return hit; }));
  CHECK(t.freeze());
}

void stop(unsigned workers, bool frozen) {
  T t({.initial_capacity = 68000, .seed = 99, .probe_width = 23, .box_capacity = 7, .credits = 2});
  constexpr unsigned size = 2337;
  auto fill = t.prepare();
  auto set = fill.bind(ht::op::set);
  for (unsigned i = 0; i < size; ++i)
    set(i, i % 13);
  fill.close();
  while (t.pending())
    t.progress();
  while (t.maintain()) {}
  CHECK(frozen ? t.freeze(workers) : t.resize_shards(workers));
  auto drain = [&] {
    for (unsigned turn = 0; t.pending(); ++turn) {
      CHECK(turn < 3000);
      for (unsigned i = 0; i < workers; ++i)
        t.progress(i);
    }
  };
  // Stop in the middle of a fragment, at a boundary and on the last
  // callback. A throw counts as a delivery and cannot be masked by stop.
  for (unsigned limit : {1u, 3u, 7u, 23u, size, size + 1}) {
    unsigned seen = 0;
    auto h = t.prepare();
    h.bind(ht::op::scan, [&](auto row) {
      CHECK(row.index == 0 && row.value == row.key % 13 && row.found);
      if (++seen == limit) {
        h.close();
        return ht::scan_action::stop;
      }
      if (limit == 3 && seen == 2)
        throw 1;
      return ht::scan_action::next;
    })();
    h.close();
    drain();
    auto end = h.outcome();
    CHECK(end.scan_stopped == (limit <= size) && !end.scan_interrupted);
    CHECK(end.submitted == 1 && end.processed == 1 && end.delivered == seen);
    CHECK(seen == std::min(limit, size));
    CHECK(bool(end.callback_error) == (limit == 3) && bool(end) == (limit != 3));
  }
  auto h = t.prepare();
  unsigned seen = 0;
  auto scan = h.bind(ht::op::scan, [&](auto row) {
    ++seen;
    if (!row.index)
      return ht::scan_action::stop;
    CHECK(row.index == 2);
    return ht::scan_action::next;
  });
  scan();
  // With a single thread emulating the team, run the peers before
  // submitting a second scan that could wait for their credits.
  if (!frozen && workers > 1)
    for (bool work = true; work;) {
      work = false;
      for (unsigned i = 0; i < workers; ++i)
        work |= t.progress(i);
    }
  h.bind(ht::op::get, [](auto row) { CHECK(row.found && row.index == 1 && row.value == 9); })(9);
  scan();
  h.close();
  drain();
  auto end = h.outcome();
  CHECK(end && end.scan_stopped && end.processed == 3 && end.delivered == size + 2);
  CHECK(seen == size + 1);
}

// A partition is one worker's output. During migration the same worker
// must cover both generations, even after a team change.
void partitions() {
  using ht::detail::Layout;
  constexpr unsigned n = 4 * Layout::regular * Layout::target + 1;
  ht::table<unsigned> t({.initial_capacity = n - 1,
                         .seed = 167,
                         .probe_width = 23,
                         .box_capacity = 19,
                         .credits = 2});
  std::vector<unsigned> keys(n);
  std::iota(keys.begin(), keys.end(), 0);
  auto fill = t.prepare();
  fill.bind(ht::op::set)(keys);
  fill.close();
  while (t.pending())
    t.progress();
  CHECK(fill.outcome() && t.stats().migrating && t.resize_shards(3));
  auto route = t.routing();
  auto check = [&] {
    std::vector<unsigned> visits(n);
    for (unsigned w = 0; w < t.workers(); ++w) {
      auto h = t.prepare(w, [](auto c) noexcept { CHECK(c && c.processed == 1); });
      auto scan = h.bind(ht::op::scan, [&, w](auto row) {
        CHECK(!row.index && row.found && row.key < n);
        CHECK(t.frozen() || route(row.key) == w);
        CHECK(++visits[row.key] == 1);
      });
      CHECK(!scan(ht::scan_scope::partition));
      h.close();
    }
    while (t.pending())
      for (unsigned i = 0; i < t.workers(); ++i)
        t.progress(i);
    CHECK(std::count(visits.begin(), visits.end(), 1u) == n);
  };
  check();
  for (unsigned i = 0; i < t.workers(); ++i)
    while (t.maintain(i)) {}
  CHECK(t.freeze(7));  // More readers than regions. Some partitions are empty.
  check();
  auto h = t.prepare(6);
  auto all = h.bind(ht::op::scan, [](auto row) { CHECK(row.found); });
  all();
  h.close();
  while (!h.done())
    t.progress(6);
  CHECK(h.outcome() && h.outcome().delivered == n);
}

int main() {
  walk(0, 3, true);
  walk(20, 1, false);
  walk(37428, 73, false);
  walk(94021, 256, true);
  interruption();
  same_session();
  interleaved(false);
  interleaved(true);
  team_interruption();
  stop_and_interrupt(1);
  stop_and_interrupt(3);
  partitions();
  stop(1, false);
  stop(2, false);
  stop(3, true);
}
