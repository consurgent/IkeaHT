// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <ikea/ht.hpp>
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

int main() {
  boundaries();
  callback_close();
  auto closed = closed_binding();
  rejects([&] { closed(1); });
  interleave();
}
