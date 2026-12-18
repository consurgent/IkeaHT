// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <ikea/ht.hpp>
#include <latch>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include "check.hpp"
#include "violation.hpp"

namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;
thread_local unsigned here;

template <class Work>
void together(T& t, Work work) {
  enum Stage { starting, submitting, draining, finished };
  std::vector<std::atomic<Stage>> stages(t.workers());
  std::barrier start(t.workers());
  std::latch done(t.workers());
  std::vector<std::thread> pool;
  pool.reserve(t.workers());
  for (unsigned i = 0; i < t.workers(); ++i)
    pool.emplace_back([&, i] {
      here = i;
      bool completed = false;
      auto h = t.prepare(i, [&](ht::completion c) noexcept {
        CHECK(c && !completed);
        completed = true;
      });
      start.arrive_and_wait();
      stages[i] = submitting;
      work(h, i);
      h.close();
      stages[i] = draining;
      while (t.pending())
        if (!t.progress(i))
          std::this_thread::yield();
      CHECK(completed);
      stages[i] = finished;
      done.count_down();
    });
  // Inspect only the drivers' own markers. stats() needs a quiescent team.
  using namespace std::chrono_literals;
  auto deadline = std::chrono::steady_clock::now() + 90s;
  while (!done.try_wait()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      constexpr const char* names[] = {"starting", "submitting", "draining", "finished"};
      std::fprintf(stderr, "progress timeout, %zu open sessions\n", t.pending());
      for (unsigned i = 0; i < t.workers(); ++i)
        std::fprintf(stderr, "worker %u %s\n", i, names[stages[i].load()]);
      CHECK(false);
    }
    std::this_thread::sleep_for(1ms);
  }
  for (auto& worker : pool)
    worker.join();
}

void settle(T& t) {
  for (unsigned turn = 0; !t.settled(); ++turn) {
    CHECK(turn < 50000);
    for (unsigned i = 0; i < t.workers(); ++i)
      t.maintain(i);
  }
}

void clients(unsigned n, unsigned rows, unsigned probes, unsigned count, unsigned reserve = 0) {
  std::fprintf(stderr, "workers=%u box=%u probes=%u keys=%u reserve=%u\n", n, rows, probes, count,
               reserve);
  T t({.initial_capacity = reserve,
       .seed = 3814,
       .probe_width = probes,
       .workers = n,
       .box_capacity = rows,
       .credits = 2});
  auto route = t.routing();
  CHECK(route.workers() == n);
  std::vector<unsigned> keys(count);
  std::iota(keys.begin(), keys.end(), 1u);
  constexpr unsigned repeats = 2237;
  together(t, [&](auto& h, unsigned i) {
    auto first = count * i / n, last = count * (i + 1) / n;
    auto part = std::span(keys).subspan(first, last - first);
    auto set = h.bind(ht::op::set, [&, i, first](auto r) {
      CHECK(!r.found && here == i && keys[first + r.index] == r.key);
    });
    set(part, part);
    // Each producer owns a disjoint key and uses both kinds of
    // submission. The FIFO must extend across binding changes.
    auto inc = h.bind(
        ht::op::modify,
        [=](unsigned k, bool found, unsigned& value) noexcept {
          CHECK(route(k) == here && found);
          ++value;
        },
        [&, i, first, part](auto r) {
          CHECK(here == i && r.key == first + 1 && r.found);
          CHECK(r.value == r.key + r.index - part.size());
        });
    for (unsigned k = 0; k < repeats; ++k)
      inc(first + 1);
    auto get = h.bind(ht::op::get, [&, i, first, part](auto r) {
      CHECK(here == i && r.index == part.size() + repeats);
      CHECK(r.key == first + 1 && r.value == r.key + repeats);
    });
    get(first + 1);
    auto add =
        h.bind(ht::op::combine, [](unsigned, bool, unsigned& v, unsigned x) noexcept { v += x; });
    for (unsigned k = 0; k < repeats; ++k)
      add(0, 1);
  });
  CHECK(t.size() == count + 1 && !t.pending() && t.routing() == route);
  auto sent = t.stats();
  CHECK(sent.transport_bytes && sent.boxes);
  std::vector<unsigned> value = keys;
  for (unsigned i = 0; i < n; ++i)
    value[count * i / n] += repeats;
  auto verify = [&] {
    together(t, [&](auto& h, unsigned i) {
      if (i == 1)
        return;
      auto get = h.bind(ht::op::get, [&, i](auto r) {
        CHECK(here == i && r.found);
        if (r.index == count)
          CHECK(!r.key && r.value == repeats * n);
        else
          CHECK(keys[r.index] == r.key && r.value == value[r.index]);
      });
      get(keys);
      get(0);
    });
  };
  verify();
  settle(t);
  std::vector<unsigned> visits(count + 1);
  together(t, [&](auto& h, unsigned i) {
    if (i != 1)
      return;
    auto scan = h.bind(ht::op::scan, [&, i](auto r) {
      CHECK(here == i && r.index < 2 && r.key <= count && r.found);
      CHECK(r.value == (r.key ? value[r.key - 1] : repeats * n));
      CHECK(visits[r.key]++ == r.index);
    });
    scan();
    scan();
  });
  for (unsigned k : visits)
    CHECK(k == 2);
  // Every producer fills the minimum credit window with repeated
  // stopped scans and lookups. Each cursor belongs to just one scan.
  std::vector<unsigned> calls(n);
  together(t, [&](auto& h, unsigned i) {
    auto any = h.bind(ht::op::scan, [&, i](auto r) {
      CHECK(here == i && r.index % 2 == 0 && r.found);
      CHECK(++calls[i] == r.index / 2 + 1);
      return ht::scan_action::stop;
    });
    auto get =
        h.bind(ht::op::get, [i](auto r) { CHECK(here == i && r.index % 2 == 1 && r.found); });
    for (unsigned j = 0; j < 17; ++j) {
      any();
      get(j);
    }
  });
  for (auto k : calls)
    CHECK(k == 17);
  if (n != 2) {
    CHECK(t.resize_shards(2));
    CHECK(t.routing() != route && t.routing().workers() == 2);
    CHECK(t.stats().retiring_transport_bytes == sent.transport_bytes);
    CHECK(!t.resize_shards(1));
    CHECK(!t.freeze());
    settle(t);
    CHECK(!t.stats().retiring_transport_bytes);
    verify();
  } else {
    CHECK(t.resize_shards(2) && !t.stats().retiring_transport_bytes);
    CHECK(t.routing() == route);
  }
  CHECK(t.freeze(3));
  try {
    (void)t.routing();
    CHECK(false);
  } catch (const std::logic_error&) {}
  CHECK(t.stats().retiring_transport_bytes != 0);
  CHECK(!t.resize_shards(2));
  verify();
  settle(t);
  CHECK(!t.stats().transport_bytes && !t.stats().retiring_transport_bytes);
}

void delayed_peer() {
  T t({.seed = 917, .workers = 2, .box_capacity = 4, .credits = 2});
  // No consumer has run by the time the partial is closed.
  bool done = false;
  unsigned seen = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(!c && c.callback_error && !c.execution_error);
    CHECK(c.processed == 3 && seen == 3 && c.delivered == 3);
    done = true;
  });
  auto op = h.bind(ht::op::set, [&](auto r) {
    ++seen;
    CHECK(r.key == 951 && r.index < 3);
    if (!r.index)
      throw 3;
    CHECK(r.value == r.index);
  });
  op(951, 1);
  op(951, 2);
  op(951, 3);
  CHECK(!t.resize_shards(1));
  CHECK(!t.stats().boxes);
  h.close();
  CHECK(!seen && !done && t.stats().boxes == 1);
  while (t.pending()) {
    t.progress(1);
    t.progress(0);
  }
  CHECK(done);
  CHECK(op.closed());
  test::violate("closed-reply", [&] { op(951, 4); });
}

void close_on_reply() {
  T t({.seed = 917, .workers = 2, .box_capacity = 4, .credits = 2});
  unsigned key = 0;
  while (t.routing()(key) != 1)
    ++key;
  unsigned done = 0, rows = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && rows == 5 && c.delivered == 5 && c.processed == 5);
    ++done;
  });
  auto set = h.bind(ht::op::set, [&](auto r) {
    h.close();
    CHECK(r.key == key && r.index == rows++ && r.value == r.index);
    test::violate("nested-reply", [&] { t.progress(0); });
  });
  for (unsigned j = 1; j <= 5; ++j)
    set(key, j);
  CHECK(t.stats().boxes == 1 && t.progress(1));
  CHECK(t.progress(0) && !done && rows == 4 && t.stats().boxes == 2);
  CHECK(t.progress(1) && t.progress(0));
  CHECK(done == 1 && !t.pending());
}

void upstream() {
  ht::config c{.seed = 1189, .workers = 2};
  auto first = ht::table<unsigned>(c).routing();
  T t(c);
  CHECK(first == t.routing());
  c.initial_capacity = 140000;
  auto wider = T(c).routing();
  CHECK(first != wider);
  unsigned different = 0;
  while (different < 1000 && wider(different) == first(different))
    ++different;
  CHECK(different < 1000);
  // Reassign a table and keep using the old upstream partition.
  // An old but still valid producer index cannot confer ownership.
  CHECK(t.resize_shards(3));
  settle(t);
  auto now = t.routing();
  CHECK(now.workers() == 3 && now != first);
  together(t, [&](auto& h, unsigned i) {
    auto add = h.bind(ht::op::modify, [now](unsigned k, bool found, unsigned& v) noexcept {
      CHECK(!found && now(k) == here);
      v = k;
    });
    for (unsigned k = 0; k < 20000; ++k)
      if (first(k) == i)
        add(k);
    CHECK(t.routing() == now);
  });
  CHECK(t.size() == 20000);
}

void local_column() {
  T t({.seed = 189, .probe_width = 3, .workers = 2, .box_capacity = 8, .credits = 2});
  auto route = t.routing();
  unsigned self = 0, remote = 0;
  while (route(self) != 0)
    ++self;
  while (route(remote) != 1)
    ++remote;

  // Even an entirely local span must leave service for an incoming box.
  bool peer_done = false;
  auto peer = t.prepare(1, [&](ht::completion c) noexcept {
    CHECK(c && c.delivered == 1);
    peer_done = true;
  });
  peer.bind(ht::op::get, [](auto) {})(self);
  peer.close();
  unsigned seen = 0;
  bool done = false;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(!c && c.callback_error && !c.execution_error);
    CHECK(c.processed == 19 && c.delivered == 19 && seen == 19);
    done = true;
  });
  auto put = h.bind(ht::op::set, [&](auto r) {
    CHECK(r.key == self && r.value == r.index && r.found == (r.index != 0));
    ++seen;
    if (!r.index)
      h.close();
    if (r.index == 2)
      throw 13;
  });
  std::vector<unsigned> keys(19, self), values(19);
  std::iota(values.begin(), values.end(), 1u);
  put(keys, values);
  CHECK(seen == 19 && !done && t.stats().boxes == 1);
  t.progress(1);
  CHECK(peer_done);
  t.progress();
  CHECK(done);

  // Release a mixed column, leaving a partial box on each lane.
  // A full local column must observe that earlier write, and a
  // following edit must wait for the local fragments of a scan.
  auto next = t.prepare([](auto c) noexcept { CHECK(c && c.processed == 20); });
  unsigned first[] = {self, remote}, init[] = {63, 71};
  auto set = next.bind(ht::op::set);
  set(first, init);
  auto inc = next.bind(
      ht::op::modify,
      [](auto, bool found, auto& v) noexcept {
        CHECK(found);
        ++v;
      },
      [](auto r) { CHECK(r.value == 63 + r.index - 2); });
  inc(std::span(keys).first(8));
  unsigned visits = 0;
  next.bind(ht::op::scan, [&](auto r) {
    CHECK(r.index == 10 && r.value == 71);
    ++visits;
  })();
  set(std::span(keys).first(8), std::span(values).first(8));
  next.bind(ht::op::get, [](auto r) { CHECK(r.index == 19 && r.value == 8); })(self);
  next.close();
  while (t.pending()) {
    t.progress();
    t.progress(1);
  }
  CHECK(visits == 2);

  // The self lane also orders a partition scan between two writes.
  // This scan has no reason to contact the idle remote worker.
  auto order = t.prepare();
  auto assign = order.bind(ht::op::set);
  assign(self, 91);
  order.bind(ht::op::scan, [&](auto r) {
    CHECK(r.index == 1 && r.key == self && r.value == 91);
    return ht::scan_action::stop;
  })(ht::scan_scope::partition);
  assign(self, 92);
  order.bind(ht::op::get, [](auto r) { CHECK(r.index == 3 && r.value == 92); })(self);
  order.close();
  for (unsigned i = 0; !order.done(); ++i) {
    CHECK(i < 100);
    t.progress();
  }
  auto status = order.outcome();
  CHECK(status && status.processed == 4 && status.delivered == 2 && status.scan_stopped);
}

void budget() {
  T single({.transport_budget = 0});
  CHECK(!single.stats().transport_bytes);
  for (unsigned n : {0u, single.max_shards() + 1}) {
    try {
      T t({.workers = n});
      CHECK(false);
    } catch (const std::invalid_argument&) {}
    try {
      (void)single.resize_shards(n);
      CHECK(false);
    } catch (const std::invalid_argument&) {}
  }
  if constexpr (sizeof(std::size_t) > 4) {
    try {
      T t({.initial_capacity = std::numeric_limits<std::size_t>::max()});
      CHECK(false);
    } catch (const std::length_error&) {}
  }
  try {
    (void)single.resize_shards(2);
    CHECK(false);
  } catch (const std::length_error&) {}
  CHECK(single.workers() == 1);
  for (unsigned n : {2u, 64u, 1024u}) {
    try {
      T t({.workers = n, .credits = ~0u});
      CHECK(false);
    } catch (const std::length_error&) {}
  }
  for (unsigned n : {0u, 257u}) {
    try {
      T t({.workers = 2, .box_capacity = n});
      CHECK(false);
    } catch (const std::invalid_argument&) {}
  }
}

int main(int argc, char** argv) {
  if (argc == 2)
    test::mistake = argv[1];
  upstream();
  local_column();
  budget();
  delayed_peer();
  close_on_reply();
  clients(2, 1, 1, 1117);
  clients(3, 17, 5, 220157);
  clients(4, 73, 256, 141971);
  // Half step, two first-touch turns per owner and unequal stripe lengths.
  clients(3, 128, 64, 18383, 450000);
  CHECK(test::mistake.empty());
}
