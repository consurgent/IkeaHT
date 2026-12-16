// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <functional>
#include <ikea/ht.hpp>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;
using H = ht::handle<unsigned, unsigned>;
template <class F>
void rejects(F call) {
  bool failed = false;
  try {
    call();
  } catch (const std::logic_error&) {
    failed = true;
  }
  CHECK(failed);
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
  rejects([&] { set(keys, std::span(vals, 1)); });
  CHECK(set(keys, vals) == 0);
  keys[0] = 4;
  vals[1] = 7;
  CHECK(t.size() == 0);
  h.close();
  h.close();
  CHECK(t.size() == 0 && t.pending() == 1 && !finishes);
  rejects([&] { set(3, 3); });
  while (t.pending())
    t.progress();
  CHECK(end && end.submitted == 2 && !end.delivered && finishes == 1 && t.size() == 2);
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
      rejects([&] { t.progress(); });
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
    rejects([&] { get(0); });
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
  rejects([&] { inc(5); });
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
    CHECK(c && c.submitted == next && c.delivered == next && delivered == next);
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
    rejects([&] { copy(key, std::span(value).first(3)); });
    t.maintain();
    if (round % 3 == 0)
      t.progress();
  }
  other.close();
  CHECK(copy(7, 1) == next++);
  h.close();
  rejects([&] { copy(7, 1); });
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
    rejects(retry);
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
  rejects([&] { first(5); });
  while (t.pending())
    t.progress();
  CHECK(delivered == 3 && completed == 1);
  rejects([&] { second(6); });
}

// Start just below the index limit without queuing a size_t worth of
// requests. The first wave can use the fast append and the last cannot.
void index_limit() {
  using namespace ht::detail;
  constexpr auto limit = std::numeric_limits<size_t>::max();
  Team team({.probe_width = 4}, true);
  auto& w = team.at(0);
  auto finish = [](ht::completion) noexcept {};
  Listener<decltype(finish)> session(w, finish);
  session.status.submitted = session.status.processed = limit - 7;
  size_t seen = 0;
  auto visit = [&](auto r) { CHECK(r.index == limit - 7 + seen++); };
  Operation<unsigned, unsigned, ht::op::read, Silent, decltype(visit)> read(session, Silent{},
                                                                            visit);
  Operation<unsigned, unsigned, ht::op::traverse, Silent, decltype(visit)> scan(session, Silent{},
                                                                                visit);
  for (size_t i = 0; i < 6; ++i)
    CHECK(Worker::append<false>(session, &read, i, 0) == limit - 7 + i);
  Word keys[] = {7, 8};
  rejects([&] { w.submit(read, Words(keys), Words{}); });
  CHECK(Worker::append<false>(session, &read, 7, 0) == limit - 1);
  rejects([&] { Worker::append<false>(session, &read, 8, 0); });
  rejects([&] { w.traverse(scan); });
  CHECK(w.submit(read, Words{}, Words{}) == limit);
  CHECK(w.progress());
  CHECK(seen == 7 && session.status && session.status.submitted == limit);
}

int main() {
  boundaries();
  callback_close();
  auto closed = closed_binding();
  rejects([&] { closed(1); });
  interleave();
  for (auto width : {1u, 2u, 3u, 16u, 127u, 256u})
    queued(width);
  reenter_binding();
  binding_ownership();
  index_limit();
}
