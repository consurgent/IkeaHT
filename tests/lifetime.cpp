// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <functional>
#include <ikea/ht.hpp>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "check.hpp"
#include "violation.hpp"

namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;
using H = ht::handle<unsigned, unsigned>;

void cannot_bind(H& h) {
  try {
    h.bind(ht::op::set);
    CHECK(false);
  } catch (const std::logic_error&) {}
}

// Check each expression a caller relies on. A throwing visitor is a
// valid choice even in a nonthrowing driver.
void execution() {
  T t;
  test::violate("worker-number", [&] { t.progress(1); });
  test::violate("pending-table", [] {
    auto active = std::make_unique<T>();
    auto h = active->prepare();
    active.reset();
  });
  ht::completion end;
  auto h = t.prepare([&](ht::completion c) noexcept {
    test::violate("nested-finish", [&] { t.progress(); });
    end = c;
  });
  unsigned seen = 0;
  auto visit = [&](auto r) {
    CHECK(r.value == 17);
    if (!seen++)
      throw 64;
  };
  auto set = h.bind(ht::op::set);
  auto get = h.bind(ht::op::get, visit);
  auto scan = h.bind(ht::op::scan, visit);
  const unsigned keys[] = {7, 7};
  const auto column = std::span<const unsigned>(keys);
  static_assert(sizeof(ht::index_type) == 8);
  static_assert(noexcept(get(7u)));
  static_assert(noexcept(get(keys)));
  static_assert(noexcept(get(column)));
  static_assert(noexcept(set(7u, 17u)));
  static_assert(noexcept(set(column, column)));
  static_assert(noexcept(scan()));
  static_assert(noexcept(h.close()));
  static_assert(noexcept(get.closed()));
  static_assert(noexcept(t.pending()));
  static_assert(noexcept(t.progress()));
  static_assert(noexcept(t.progress(0)));
  static_assert(noexcept(h.done()));
  static_assert(noexcept(h.outcome()));
  static_assert(noexcept(bool(h.outcome())));
  CHECK(!get.closed() && !h.done());
  CHECK(set(7, 17) == 0);
  CHECK(set(column.first(1), column) == ht::no_index);
  CHECK(get(7) == 1 && get(keys) == 2);
  CHECK(scan() == 4);
  h.close();
  CHECK(get.closed() && set.closed() && scan.closed());
  cannot_bind(h);
  test::violate("closed-scan", [&] { scan(); });
  while (t.pending())
    t.progress();
  CHECK(h.done() && !h.outcome() && !end);
  CHECK(end.submitted == 5 && end.processed == 5 && end.delivered == 4 && seen == 4);
  CHECK(end.submission_error == ht::rejection::unequal_columns);
  CHECK(h.outcome().submission_error == end.submission_error);
  CHECK(end.callback_error && !end.execution_error && !end.scan_interrupted);
}

void boundaries() {
  T t;
  ht::completion end;
  unsigned finishes = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    end = c;
    ++finishes;
  });
  auto set = h.bind(ht::op::set);
  unsigned keys[] = {1, 2};
  unsigned vals[] = {0, 4};
  CHECK(set(keys, std::span(vals, 1)) == ht::no_index);
  CHECK(set(keys, vals) == 0);
  keys[0] = 4;
  vals[1] = 7;
  CHECK(t.size() == 0);
  h.close();
  h.close();
  CHECK(t.size() == 0 && t.pending() == 1 && !finishes);
  CHECK(set.closed());
  test::violate("closed-row", [&] { set(3, 3); });
  test::violate("closed-span", [&] { set(keys, vals); });
  while (t.pending())
    t.progress();
  CHECK(!end && end.submission_error == ht::rejection::unequal_columns);
  CHECK(end.processed == 2 && end.submitted == 2 && !end.delivered && finishes == 1 &&
        t.size() == 2);
  unsigned visited = 0;
  auto again = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.delivered == 3);
    ++finishes;
  });
  auto get = again.bind(ht::op::get, [&](auto r) {
    ++visited;
    CHECK(r.key == r.index + 1);
    CHECK(r.found == (r.key != 3) && r.value == (r.key == 2 ? 4 : 0));
  });
  CHECK(get(1) == 0);
  CHECK(get(2) == 1);
  CHECK(get(3) == 2);
  again.close();
  CHECK(!visited);
  while (t.pending())
    t.progress();
  CHECK(visited == 3 && finishes == 2);
}

void outcome() {
  T t;
  auto h = t.prepare();
  test::violate("open-outcome", [&] { (void)h.outcome(); });
  unsigned visited = 0;
  auto get = h.bind(ht::op::get, [&](auto r) {
    CHECK(!r.found && r.index == visited++);
    if (r.index == 1)
      throw 42;
  });
  get(7);
  const unsigned more[]{8, 7};
  get(more);
  h.close();
  CHECK(!h.done());
  test::violate("pending-outcome", [&] { (void)h.outcome(); });
  auto kept = std::move(h);
  cannot_bind(h);
  while (t.pending())
    t.progress();
  CHECK(!h.done() && kept.done() && visited == 3);
  cannot_bind(kept);
  test::violate("moved-outcome", [&] { (void)h.outcome(); });
  auto end = kept.outcome();
  CHECK(!end && end.delivered == 3 && end.submitted == 3 && end.processed == 3);
  CHECK(!end.execution_error && end.callback_error && !kept.outcome());
  try {
    std::rethrow_exception(end.callback_error);
  } catch (int value) {
    CHECK(value == 42);
  }
}

void setup() {
  T t;
  unsigned finishes = 0;
  auto finish = [&](ht::completion c) noexcept {
    CHECK(c && !c.submitted);
    ++finishes;
  };
  std::weak_ptr<int> marker;
  auto stale = [&] {
    auto h = t.prepare(finish);
    auto hold = std::make_shared<int>(0);
    marker = hold;
    auto read = h.bind(ht::op::get, [hold](auto) { std::terminate(); });
    read(std::span<const unsigned>{});
    CHECK(!h.done() && t.pending() == 1);
    return read;
  }();
  CHECK(!t.pending() && !finishes && marker.expired());
  CHECK(stale.closed());
  test::violate("setup-drop", [&] { stale(1); });
  auto empty = t.prepare(0, finish);
  empty.close();
  CHECK(!empty.done() && !finishes && t.pending() == 1);
  CHECK(t.progress() && empty.done() && finishes == 1);
  CHECK(empty.outcome() && !empty.outcome().submitted);
  auto unused = t.prepare(finish);
  unused = t.prepare(0);
  CHECK(t.pending() == 1 && finishes == 1);
}

// A callable can release the last handle before registration finishes.
// Neither its prior bindings nor the just-constructed one can run.
void discard_during_setup() {
  T t;
  std::optional<H> h(t.prepare([](auto) noexcept { std::terminate(); }));
  auto first = h->bind(ht::op::set);
  struct Drop {
    std::optional<H>& h;
    explicit Drop(std::optional<H>& h) : h(h) {}
    Drop(Drop&& other) noexcept : h(other.h) { h.reset(); }
    void operator()(ht::result<unsigned, unsigned>) const { std::terminate(); }
  };
  auto last = h->bind(ht::op::get, Drop(h));
  CHECK(!t.pending());
  CHECK(first.closed() && last.closed());
  test::violate("setup-discard", [&] { first(7, 42); });
  test::violate("setup-attach", [&] { last(7); });
}

// An earlier handle can release this one after admission but before
// the first row is copied. The current call must still finish.
void discard_during_admission() {
  T t;
  unsigned finished = 0;
  auto first = t.prepare();
  std::optional<H> next(t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.processed == 1);
    ++finished;
  }));
  auto put = next->bind(ht::op::set);
  first.bind(ht::op::get, [&](auto) { next.reset(); })(1);
  put(2, 5);
  CHECK(!next && !finished);
  first.close();
  while (t.pending())
    t.progress();
  CHECK(first.outcome() && finished == 1 && t.size() == 1);
  CHECK(put.closed());
}

void exception_lifetime(bool detached) {
  T t;
  std::weak_ptr<int> marker;
  auto held = [&] {
    std::optional<H> h(t.prepare());
    auto get = h->bind(ht::op::get, [&](auto) {
      auto object = std::make_shared<int>(7);
      marker = object;
      throw object;
    });
    get(1);
    h->close();
    if (detached)
      h.reset();
    while (t.pending())
      t.progress();
    CHECK(marker.expired() == detached);
    return get;
  }();
  CHECK(marker.expired());
  CHECK(held.closed());
}

void callback_close() {
  for (unsigned when : {0, 3, 7, 9}) {
    T t({.probe_width = 4});
    std::optional<H> h;
    ht::completion status;
    unsigned n = 0, callbacks = 0;
    h.emplace(t.prepare([&](ht::completion c) noexcept {
      ++n;
      status = c;
    }));
    auto get = h->bind(ht::op::get, [&](auto r) {
      ++callbacks;
      CHECK(!r.found && r.index == r.key);
      test::violate("nested-drive", [&] { t.progress(); });
      if (r.index == when)
        h.reset();
      if (r.index == 1 || r.index == 5)
        throw std::runtime_error("visitor");
    });
    const unsigned data[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    get(data);
    while (t.pending())
      t.progress();
    CHECK(!h && n == 1 && callbacks == 10);
    CHECK(!status && status.callback_error && !status.execution_error);
    CHECK(status.submitted == 10 && status.processed == 10 && status.delivered == 10);
    CHECK(get.closed());
  }
}

auto closed_binding() {
  T t;
  std::weak_ptr<int> marker;
  auto h = t.prepare([&](ht::completion end) noexcept {
    CHECK(end && end.delivered == 1);
    CHECK(marker.expired());
  });
  auto token = std::make_shared<int>(0);
  marker = token;
  auto get = h.bind(ht::op::get, [capture = std::move(token)](auto) { ++*capture; });
  get(1);
  h.close();
  while (t.pending())
    t.progress();
  return get;
}

void interleave() {
  T t;
  std::vector<unsigned> results;
  unsigned finished = 0;
  auto finish = [&](ht::completion s) noexcept {
    CHECK(s);
    ++finished;
  };
  auto a = t.prepare(finish);
  auto b = t.prepare(finish);
  auto inc = a.bind(ht::op::modify, [](unsigned, bool, unsigned& n) noexcept { ++n; });
  auto see = b.bind(ht::op::get, [&](auto r) { results.push_back(r.value); });
  for (unsigned i = 0; i < 32; ++i) {
    inc(5);
    see(5);
  }
  a = std::move(b);
  CHECK(finished == 0);
  CHECK(inc.closed());
  a.close();
  while (t.pending())
    t.progress();
  CHECK(results.size() == 32 && finished == 2);
  for (unsigned i = 0; i < 32; ++i)
    CHECK(results[i] == i + 1);
}

// A producer may be holding a partial column for a different handle.
// In particular a span, even an empty one, returns the next index in
// its own session. Both kinds of submission belong to the same stream.
void queued(unsigned width) {
  T t({.probe_width = width});
  std::array<unsigned, 4> key{7, 7, 7, 7};
  std::array<unsigned, 4> value{1, 1, 1, 1};
  size_t next = 0, delivered = 0;
  unsigned completed = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(!c && c.submission_error == ht::rejection::unequal_columns);
    CHECK(c.processed == next && c.submitted == next && c.delivered == next && delivered == next);
    ++completed;
  });
  auto other = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.submitted == 13 && c.delivered == 0);
    ++completed;
  });
  auto unrelated = other.bind(ht::op::set);
  auto add = h.bind(
      ht::op::combine, [](unsigned, bool, unsigned& n, unsigned v) noexcept { n += v; },
      [&](auto r) {
        CHECK(r.index == delivered && r.key == 7 && r.value == delivered);
        ++delivered;
      });
  auto copy = add;
  for (unsigned round = 0; round < 13; ++round) {
    for (unsigned j = 0; j < width + round; ++j) {
      auto& issue = j % 2 ? copy : add;
      CHECK(issue(7, 1) == next++);
    }
    CHECK(unrelated(9, round) == round);
    CHECK(copy(std::span<const unsigned>{}, std::span<const unsigned>{}) == next);
    CHECK(add(key, value) == next);
    next += key.size();
    CHECK(copy(key, std::span(value).first(3)) == ht::no_index);
    t.maintain();
    if (round % 3 == 0)
      t.progress();
  }
  other.close();
  CHECK(copy(7, 1) == next++);
  h.close();
  CHECK(copy.closed() && add.closed());
  while (t.pending())
    t.progress();
  CHECK(completed == 2 && t.size() == 2);
}

void reenter_binding() {
  T t({.probe_width = 5});
  auto h = t.prepare([](ht::completion c) noexcept { CHECK(c && c.delivered == 11); });
  std::function<void()> retry;
  auto get = h.bind(ht::op::get, [&](auto r) {
    CHECK(!r.found && r.index == r.key);
    test::violate("nested-submit", retry);
  });
  retry = [&] { get(42); };
  for (unsigned i = 0; i < 11; ++i)
    CHECK(get(i) == i);
  h.close();
  while (t.pending())
    t.progress();
}

void binding_ownership() {
  T t;
  unsigned completed = 0, delivered = 0;
  auto finish = [&](ht::completion c) noexcept {
    CHECK(c && c.submitted == 4 && c.delivered == 4);
    ++completed;
  };
  auto from = t.prepare(finish);
  std::optional<H> to;
  struct Visitor {
    H& original;
    std::optional<H>& target;
    unsigned& count;
    Visitor(H& from, std::optional<H>& to, unsigned& n) : original(from), target(to), count(n) {}
    Visitor(Visitor&& other) noexcept : Visitor(other.original, other.target, other.count) {
      target.emplace(std::move(original));
    }
    void operator()(ht::result<unsigned, unsigned> r) {
      CHECK(r.index < 3);
      ++count;
    }
  };
  auto first = from.bind(ht::op::get, Visitor(from, to, delivered));
  auto second = std::move(first);
  CHECK(first(5) == 0 && second(6) == 1);
  second = to->bind(ht::op::get, [](auto r) { CHECK(r.index == 3); });
  CHECK(first(7) == 2 && second(8) == 3);
  to.reset();
  CHECK(first.closed());
  while (t.pending())
    t.progress();
  CHECK(delivered == 3 && completed == 1);
  CHECK(second.closed());
}

// A callable can own objects that drive other handles on destruction.
// Admission and delivery must keep their guards through user lifetimes.
void callable_lifetime() {
  T t;
  unsigned completed = 0, destroyed = 0;
  auto finish = [&](ht::completion c) noexcept {
    CHECK(c && c.submitted == 1 && c.delivered == 1);
    ++completed;
  };
  auto first = t.prepare(finish);
  auto second = t.prepare(finish);
  struct Visitor {
    T& table;
    H& peer;
    unsigned& count;
    bool active = false;
    Visitor(T& t, H& h, unsigned& n) : table(t), peer(h), count(n) {}
    Visitor(Visitor&& other) : Visitor(other.table, other.peer, other.count) {
      test::violate("nested-construction", [&] { table.progress(); });
      active = true;
    }
    ~Visitor() {
      if (active) {
        test::violate("nested-destruction", [&] { table.maintain(); });
        peer.close();
        ++count;
      }
    }
    void operator()(ht::result<unsigned, unsigned> r) const { CHECK(r.key == 1); }
  };
  auto get = first.bind(ht::op::get, Visitor(t, second, destroyed));
  get(1);
  first.close();
  auto read = second.bind(ht::op::get, [](auto row) { CHECK(row.key == 2); });
  read(2);
  while (t.pending())
    t.progress();
  CHECK(completed == 2 && destroyed == 1);
  CHECK(read.closed());
}

void close_during_bind() {
  for (bool fail : {false, true}) {
    T t;
    unsigned finished = 0;
    auto h = t.prepare([&](ht::completion c) noexcept {
      CHECK(c && c.submitted == 1 && !c.delivered);
      ++finished;
    });
    h.bind(ht::op::set)(9, 17);
    struct Closing {
      H& h;
      bool fail;
      Closing(H& h, bool fail) : h(h), fail(fail) {}
      Closing(Closing&& other) : Closing(other.h, other.fail) {
        h.close();
        if (fail)
          throw std::runtime_error("binding failed");
      }
      void operator()(ht::result<unsigned, unsigned>) const { std::terminate(); }
    };
    bool caught = false;
    try {
      auto get = h.bind(ht::op::get, Closing(h, fail));
      CHECK(get.closed());
    } catch (const std::runtime_error&) {
      caught = true;
    }
    CHECK(caught == fail && !finished);
    while (t.pending())
      t.progress();
    CHECK(finished == 1 && t.size() == 1);
  }
}

// Start just below the index limit without issuing 2^64
// requests. The first wave can use the fast append and the last cannot.
void index_limit(bool many_scan_rows) {
  using namespace ht::detail;
  constexpr auto limit = ht::no_index;
  Team team({.probe_width = 4}, true);
  auto& w = team.at(0);
  auto finish = [](ht::completion) noexcept {};
  Listener<decltype(finish)> session(w, finish);
  session.status.submitted = session.status.processed = limit - 7;
  if (many_scan_rows)
    session.status.delivered = limit - 3;
  size_t seen = 0;
  auto visit = [&](auto r) { CHECK(r.index == limit - 7 + seen++); };
  Operation<unsigned, unsigned, ht::op::get_t, Silent, decltype(visit)> read(session, Silent{},
                                                                             visit);
  Operation<unsigned, unsigned, ht::op::scan_t, Silent, decltype(visit)> scan(session, Silent{},
                                                                              visit);
  for (size_t i = 0; i < 6; ++i)
    CHECK(Worker::append<false>(session, &read, i, 0) == limit - 7 + i);
  Word keys[] = {7, 8};
  CHECK(w.submit(read, Words(keys)) == ht::no_index);
  CHECK(session.status.submission_error == ht::rejection::index_limit);
  CHECK(session.next_index() == limit - 1);
  CHECK(Worker::append<false>(session, &read, 7, 0) == limit - 1);
  CHECK(Worker::append<false>(session, &read, 8, 0) == ht::no_index);
  CHECK(w.traverse(scan, ht::scan_scope::all) == ht::no_index);
  CHECK(w.traverse(scan, ht::scan_scope::partition) == ht::no_index);
  CHECK(w.submit(read, Words{}, Words{}) == limit);
  CHECK(w.progress());
  CHECK(seen == 7 && !session.status && session.status.submitted == limit);
  CHECK(session.status.processed == limit);
  CHECK(session.status.delivered == (many_scan_rows ? limit : 7));
}

int main(int argc, char** argv) {
  if (argc == 2)
    test::mistake = argv[1];
  execution();
  setup();
  outcome();
  discard_during_setup();
  discard_during_admission();
  exception_lifetime(false);
  exception_lifetime(true);
  boundaries();
  callback_close();
  auto closed = closed_binding();
  CHECK(closed.closed());
  test::violate("table-gone", [&] { closed(1); });
  interleave();
  for (auto width : {1u, 2u, 3u, 16u, 127u, 256u})
    queued(width);
  reenter_binding();
  binding_ownership();
  callable_lifetime();
  close_during_bind();
  index_limit(false);
  index_limit(true);
  CHECK(test::mistake.empty());
}
