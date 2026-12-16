// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdlib>
#include <ikea/ht.hpp>
#include <numeric>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using namespace ikea::ht::detail;

// Local to this executable. Arm only across a controlled storage call.
static bool fail_array = false;
static bool fail_generation = false;
void* operator new(size_t n) {
  if (fail_generation && n == sizeof(Generation)) {
    fail_generation = false;
    throw std::bad_alloc();
  }
  if (void* p = std::malloc(n ? n : 1))
    return p;
  throw std::bad_alloc();
}
void* operator new[](size_t n) {
  if (fail_array) {
    fail_array = false;
    throw std::bad_alloc();
  }
  return ::operator new(n);
}
[[gnu::noinline]] void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, size_t) noexcept {
  ::operator delete(p);
}
void operator delete[](void* p) noexcept {
  ::operator delete(p);
}
void operator delete[](void* p, size_t) noexcept {
  ::operator delete(p);
}

void interrupted_bucket() {
  Store store({.seed = 35}, true);
  Layout layout(1, false);
  auto k = Field::pack({0, 128});
  auto src = std::make_unique<Generation>(layout, Packing(k, Field::pack({0, 500})), store.salt);
  Overflow::Work work;
  Scratch rows;
  for (unsigned i = 0; i < 40; ++i) {
    Word code = Word(i) << 24;
    rows.codes[i] = code;
    src->write(src->probe(code), code, {}, i ? i + 300 : 1, work);
  }
  src->population = 40;
  auto& dest = store.current;
  dest = std::make_unique<Generation>(layout.next(), Packing(k, k), store.salt);
  dest->source = std::move(src);
  dest->participants = 1;
  Owner owner(store);
  fail_array = true;
  bool failed = false;
  try {
    owner.step();
  } catch (const std::bad_alloc&) {
    failed = true;
  }
  CHECK(failed && !fail_array && dest->population == 1 && dest->source->population == 39);
  CHECK(store.size() == 40 && dest->source->range(0).open);
  owner.read(rows.view(40));
  for (unsigned i = 0; i < 40; ++i)
    CHECK(rows.found[i] && rows.values[i] == (i ? 300 + i : 1));
  // The second row still needs a back allocation. Never repeat the
  // modifier after its first invocation even when the commit fails.
  unsigned calls = 0, done = 0;
  auto inc = [&](unsigned, Answer a) noexcept {
    CHECK(a.found);
    ++calls;
    return Answer{a.value + 1, true};
  };
  fail_array = true;
  failed = false;
  try {
    owner.write<false>(rows.view(40), false, done, inc);
  } catch (const std::bad_alloc&) {
    failed = true;
  }
  CHECK(failed && done == 1 && calls == 2);
  owner.read(rows.view(40));
  CHECK(rows.values[0] == 2 && rows.values[1] == 301);
  auto change = [&](unsigned i, Answer a) noexcept {
    ++calls;
    CHECK(a.found);
    return Answer{a.value + 100, i % 9 != 0};
  };
  owner.write<true>(rows.view(40), false, done, change);
  CHECK(done == 40 && calls == 42 && store.size() == 35);
  while (owner.step()) {}
  CHECK(!dest->source && dest->population == 35);
  owner.read(rows.view(40));
  for (unsigned i = 0; i < 40; ++i) {
    CHECK(bool(rows.found[i]) == (i % 9 != 0));
    CHECK(rows.values[i] == (i % 9 ? 400 + i : 0));
  }
  CHECK(dest->values.exceptions() == 35);
}

void automatic_failure() {
  ht::table<unsigned> t({.seed = 7});
  constexpr unsigned n = Layout::target * Layout::regular;
  std::vector<unsigned> keys(n);
  std::iota(keys.begin(), keys.end(), 0);
  auto h = t.prepare([](ht::completion c) noexcept { CHECK(c && c.processed == n + 1); });
  auto add = h.bind(ht::op::set);
  add(keys);
  CHECK(t.size() == n);
  add(n);
  h.close();
  fail_generation = true;
  while (t.pending())
    t.progress();
  CHECK(!fail_generation && t.size() == n + 1 && t.stats().stalled_workers == 1);
  CHECK(!t.settled() && !t.freeze());
  fail_generation = true;
  bool failed = false;
  try {
    t.maintain();
  } catch (const std::bad_alloc&) {
    failed = true;
  }
  CHECK(failed && !fail_generation && !t.settled());
  while (t.maintain()) {}
  CHECK(t.settled() && t.size() == n + 1 && t.stats().half);
  unsigned rows = 0;
  auto scan = t.prepare([&](ht::completion c) noexcept { CHECK(c && rows == n + 1); });
  scan.bind(ht::op::scan, [&](auto r) {
    ++rows;
    CHECK(r.key <= n);
  })();
  scan.close();
  while (t.pending())
    t.progress();
}
int main() {
  interrupted_bucket();
  automatic_failure();
}
