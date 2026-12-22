// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdlib>
#include <ikea/ht.hpp>
#include <new>
#include <numeric>
#include <random>
#include <span>
#include <unordered_map>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using namespace ikea::ht::detail;

// Local to this executable. Arm only across a controlled storage call.
static bool fail_array = false;
static bool fail_generation = false;
static bool fail_next = false;
void* operator new(size_t n) {
  if (fail_next) {
    fail_next = false;
    throw std::bad_alloc();
  }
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
// Sanitizer runtimes can provide a separate nonthrowing allocator.
// The optional reply pool must see the same injected failure there.
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  try {
    return ::operator new[](n);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
[[gnu::noinline]] void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, size_t) noexcept {
  ::operator delete(p);
}
[[gnu::noinline]] void operator delete[](void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p, size_t) noexcept {
  ::operator delete[](p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
  ::operator delete[](p);
}

void registration_failure() {
  ht::table<unsigned> t;
  for (int step = 0; step < 4; ++step) {
    unsigned finished = 0;
    unsigned seen = 0;
    bool caught = false;
    try {
      fail_next = step == 0;
      auto h = t.prepare([&](ht::completion end) noexcept {
        CHECK(end && end.processed == 1 && end.delivered == 1);
        ++finished;
      });
      fail_next = step == 1;
      auto get = h.bind(ht::op::get, [&](auto r) {
        CHECK(!r.found && r.index == 0);
        ++seen;
      });
      if (step == 3)
        get(7);
      fail_next = true;
      (void)h.bind(ht::op::set);
    } catch (const std::bad_alloc&) {
      caught = true;
    }
    CHECK(caught && !fail_next && !finished && t.pending() == (step == 3));
    while (t.pending())
      t.progress();
    CHECK(seen == finished && finished == (step == 3));
  }
}

void interrupted_bucket(bool split) {
  Store store({.seed = 35}, true);
  Layout layout(1, split);
  auto k = Field::pack({0, 128});
  auto src = std::make_unique<Generation>(layout, Packing(k, Field::pack({0, 500})), store.salt);
  Overflow::Work work;
  Scratch rows;
  for (unsigned i = 0; i < 40; ++i) {
    // Both placements use the first source bucket. In the split case
    // its first live lane goes to the first bucket of the upper child.
    Word code = (Word(i) << 24) | (split ? Layout::regular : 0);
    rows.codes[i] = code;
    src->write(src->probe(code), code, {}, i ? i + 300 : 1, work);
  }
  src->population = 40;
  auto& dest = store.current;
  dest = std::make_unique<Generation>(layout.next(), Packing(k, k), store.salt);
  dest->source = std::move(src);
  dest->expect_owners(1);
  Owner owner(store);
  fail_array = true;
  bool failed = false;
  try {
    owner.maintain();
  } catch (const std::bad_alloc&) {
    failed = true;
  }
  CHECK(failed && !fail_array && dest->population == 1 && dest->source->population == 39);
  CHECK(store.size() == 40 && dest->source->range(0).open && !dest->source->range(0).prefix);
  owner.read(rows.view(40));
  for (unsigned i = 0; i < 40; ++i)
    CHECK(rows.found[i] && rows.values[i] == (i ? 300 + i : 1));
  // The second row still needs a back allocation. Never repeat the
  // modifier after its first invocation even when the commit fails.
  unsigned calls = 0;
  Failures failures;
  auto inc = [&](unsigned, Answer a) noexcept {
    CHECK(a.found);
    ++calls;
    return Answer{a.value + 1, true};
  };
  fail_array = true;
  owner.write<false>(rows.view(40), false, failures, inc);
  CHECK(!fail_array && failures.error && failures.count == 1 && calls == 40);
  CHECK(rows.found[1] == Wave::failed);
  owner.read(rows.view(40));
  for (unsigned i = 0; i < 40; ++i)
    CHECK(rows.found[i] && rows.values[i] == (i > 1 ? 301 + i : i ? 301 : 2));
  // Keep the first committed value across retry in one case and erase it
  // in the other. The destination is no longer empty despite prefix zero.
  auto keep = [split](unsigned i) { return i % 9 != 0 || (split && i == 0); };
  auto change = [&](unsigned i, Answer a) noexcept {
    ++calls;
    CHECK(a.found);
    return Answer{a.value + 100, keep(i)};
  };
  owner.write<true>(rows.view(40), false, failures, change);
  unsigned live = split ? 36 : 35;
  CHECK(failures.count == 1 && calls == 80 && store.size() == live);
  while (owner.maintain()) {}
  CHECK(!dest->source && dest->population == live);
  owner.read(rows.view(40));
  for (unsigned i = 0; i < 40; ++i) {
    CHECK(bool(rows.found[i]) == keep(i));
    CHECK(rows.values[i] == (keep(i) ? (i > 1 ? 401 + i : i ? 401 : 102) : 0));
  }
  CHECK(dest->values.outliers() == 35);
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
  // A retry which cannot start because of a scan must leave the
  // automatic failure visible, including after the scan ends.
  auto reader = t.prepare([](auto c) noexcept { CHECK(c && c.delivered == n + 1); });
  reader.bind(ht::op::scan, [](auto) {})();
  reader.close();
  CHECK(t.progress() && t.pending() && !t.maintain());
  while (t.pending())
    t.progress();
  CHECK(t.stats().stalled_workers == 1);
  fail_generation = true;
  bool failed = false;
  try {
    t.maintain();
  } catch (const std::bad_alloc&) {
    failed = true;
  }
  CHECK(failed && !fail_generation && !t.settled());
  CHECK(t.stats().stalled_workers == 1 && !t.progress());
  while (t.maintain()) {}
  CHECK(t.settled() && t.size() == n + 1 && t.stats().half && !t.stats().stalled_workers);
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
// Change owners after the generation decision, again after just one
// owner acknowledges, and once more before the last residual is read.
void partial_handoff() {
  constexpr auto n = 4 * Layout::regular * Layout::target + 1;
  ht::table<unsigned, unsigned> t({.initial_capacity = n - 1, .seed = 965});
  std::vector<unsigned> keys(n);
  std::iota(keys.begin(), keys.end(), 1u);
  auto finish = [](ht::completion c) noexcept { CHECK(c); };
  auto h = t.prepare(finish);
  h.bind(ht::op::set)(keys, keys);
  h.close();
  while (t.pending())
    t.progress();
  auto before = t.stats();
  CHECK(before.migrating && before.source_entries == n && t.max_shards() == 4);
  CHECK(!t.resize_shards(5));
  fail_array = true;
  try {
    (void)t.resize_shards(3);
    CHECK(false);
  } catch (const std::bad_alloc&) {}
  CHECK(!fail_array && t.workers() == 1 && t.stats().source_entries == n);
  CHECK(t.resize_shards(3));
  while (t.maintain(0)) {}
  auto part = t.stats();
  CHECK(part.migrating && part.source_entries > 0 && part.source_entries < n);
  CHECK(t.resize_shards(4));
  CHECK(t.stats().source_entries == part.source_entries);
  for (unsigned i = 0; i < 3; ++i)
    CHECK(t.maintain(0));
  // The number of owners grew after one of three had finished. Neither
  // the old count nor its remainder covers the fourth owner's region.
  for (unsigned i = 0; i < 3; ++i)
    while (t.maintain(i)) {}
  CHECK(t.stats().migrating && t.stats().source_entries > 0);
  CHECK(t.resize_shards(1));
  unsigned seen = 0;
  auto read = t.prepare(finish);
  read.bind(ht::op::get, [&](auto r) {
    CHECK(r.key == r.index + 1 && r.value == r.key && r.found);
    ++seen;
  })(keys);
  read.close();
  while (t.pending())
    t.progress();
  while (t.maintain()) {}
  CHECK(t.size() == n && t.settled() && seen == n);
  CHECK(t.freeze(3));
  fail_array = true;
  try {
    (void)t.unfreeze(3);
    CHECK(false);
  } catch (const std::bad_alloc&) {}
  CHECK(!fail_array && t.frozen() && t.workers() == 3 && t.size() == n);
  auto verify = t.prepare(2);
  verify.bind(ht::op::get, [](auto r) { CHECK(r.found && r.key == r.value); })(keys);
  verify.close();
  while (!verify.done())
    t.progress(2);
  CHECK(verify.outcome() && verify.outcome().delivered == n && t.unfreeze(3));
}

// Compare whole waves with one request at a time. Mix every kind of edit
// over repeated keys, shared fingerprints, wide fields and full buckets,
// before, during and after migrations. An allocation can fail at any
// row. It costs that request alone and leaves its key as it was.
void waves(unsigned seed) {
  std::mt19937_64 random(seed);
  Store store({.seed = seed}, true);
  Owner owner(store);
  std::vector<Word> crowded(1200), broad(60000);
  for (unsigned i = 0; i < crowded.size(); ++i)
    crowded[i] = (i % 16 * 60) | (i % 3 << 13) | (Word(i % 97 ? i / 48 : i << 20) << 24);
  for (auto& code : broad)
    code = random() >> 20;
  std::unordered_map<Word, Word> truth;
  auto lookup = [&](Word code) {
    auto p = truth.find(code);
    return p == truth.end() ? Answer{} : Answer{p->second, true};
  };
  unsigned rows = 0, hits = 0, lost = 0, moving = 0, crossing = 0;
  for (unsigned round = 0; round < 4000; ++round) {
    const auto& keys = random() % 3 ? broad : crowded;
    const unsigned n = 1 + random() % wave_limit;
    const size_t span = 1 + random() % keys.size();
    // Fill, then drain. Change the usual width of a value to repack.
    const unsigned phase = round / 500, fill = phase % 4 < 2 ? 90 : 35;
    const Word limit = phase % 2 ? 60000 : 100;
    const unsigned kind = random() % 100 < fill ? random() % 2 : 2;
    Scratch data{};
    std::array<Word, wave_limit> operands;
    std::array<unsigned, wave_limit> calls{};
    for (unsigned i = 0; i < n; ++i) {
      data.codes[i] = keys[random() % span];
      data.values[i] = operands[i] = random() % 23 ? random() % limit : random();
    }
    auto after = [&](unsigned i, Answer before) noexcept {
      auto next = kind ? before.value + operands[i] : operands[i];
      return kind == 2 || (kind && next % 7 == 0) ? Answer{} : Answer{next, true};
    };
    if (auto* g = store.current.get(); g && g->source) {
      ++moving;
      for (unsigned i = 0; i < n; ++i)
        crossing += g->source->location(data.codes[i]) == Location::crossing;
    }
    Failures failures;
    auto run = [&](auto report) {
      constexpr bool replies = decltype(report)::value;
      if (kind == 0)
        owner.write<replies>(data.view(n), true, failures, AssignmentEdit{data.values});
      else if (kind == 1)
        owner.write<replies>(data.view(n), false, failures, [&](unsigned i, Answer a) noexcept {
          ++calls[i];
          return after(i, a);
        });
      else
        owner.write<replies>(data.view(n), false, failures, Erasure{});
    };
    const bool report = random() % 2, armed = store.current && random() % 2;
    fail_array = armed;
    report ? run(std::true_type{}) : run(std::false_type{});
    CHECK(failures.count == (armed && !fail_array) && bool(failures.error) == failures.count);
    fail_array = false;
    unsigned failed = 0;
    for (unsigned i = 0; i < n; ++i) {
      auto before = lookup(data.codes[i]);
      hits += before.found;
      CHECK(calls[i] == (kind == 1));
      if (data.found[i] == Wave::failed) {
        ++failed;
        continue;
      }
      CHECK(!report || (data.values[i] == before.value && data.found[i] == before.found));
      if (auto a = after(i, before); a.found)
        truth[data.codes[i]] = a.value;
      else
        truth.erase(data.codes[i]);
    }
    CHECK(failed == failures.count && store.size() == truth.size());
    rows += n;
    lost += failed;
    if (random() % 4)
      owner.assist(1 + random() % 8);
  }
  CHECK(hits > rows / 4 && hits < rows * 3 / 4);
  CHECK(moving > 300 && crossing > 10000 && lost);
  for (auto* keys : {&crowded, &broad})
    for (auto code : *keys) {
      Scratch data;
      data.codes[0] = code;
      owner.read(data.view(1));
      auto a = lookup(code);
      CHECK(data.found[0] == a.found && data.values[0] == a.value);
    }
}

// Without its first storage the table can hold nothing. Every request
// of the packet fails and the next packet starts again.
void first_storage(unsigned workers) {
  ht::table<unsigned> t({.seed = 7, .workers = workers});
  std::vector<unsigned> keys;
  for (unsigned key = 0; keys.size() < 3; ++key)
    if (t.routing()(key) == workers - 1)
      keys.push_back(key);
  for (bool fail : {true, false}) {
    unsigned seen = 0;
    fail_generation = fail;
    auto h = t.prepare();
    h.bind(ht::op::set, [&](auto r) { seen += !r.found; })(keys);
    h.close();
    while (t.pending())
      for (unsigned i = 0; i < workers; ++i)
        t.progress(i);
    auto end = h.outcome();
    unsigned expected = fail ? 0 : 3;
    CHECK(!fail_generation && bool(end.execution_error) == fail && end.submitted == 3);
    CHECK(end.processed == expected && end.delivered == expected && seen == expected);
    CHECK(t.size() == expected);
  }
}

void failed_packet(bool report, unsigned width, bool local = false, bool combined = false) {
  ht::table<unsigned, unsigned> t({.seed = 7,
                                   .probe_width = width,
                                   .workers = 2,
                                   .box_capacity = local ? 3u : 8u,
                                   .credits = 2});
  auto drain = [&] {
    while (t.pending()) {
      t.progress(1);
      t.progress(0);
    }
  };
  auto route = t.routing();
  unsigned key = 0;
  while (route(key) != (local ? 0u : 1u))
    ++key;
  auto seed = t.prepare([](ht::completion c) noexcept { CHECK(c); });
  seed.bind(ht::op::set)(key, 1);
  seed.close();
  drain();
  ht::completion end;
  auto edit =
      report ? t.prepare([&](ht::completion c) noexcept { end = std::move(c); }) : t.prepare();
  unsigned calls = 0;
  auto change = [&](unsigned, bool found, unsigned& value) noexcept {
    CHECK(found && value == (calls ? 2u : 1u));
    value = ++calls == 2 ? ~0u : calls + 1;
  };
  unsigned repeated[] = {key, key, key};
  if (combined) {
    auto set = edit.bind(ht::op::set);
    CHECK(set(repeated, std::span(repeated, 2)) == ht::no_index);
  }
  fail_array = true;
  if (report)
    edit.bind(ht::op::modify, change, [combined](auto r) {
      CHECK((!r.index && r.value == 1) || (r.index == 2 && r.value == 2));
      if (combined)
        throw 17;
    })(repeated);
  else
    edit.bind(ht::op::modify, change)(repeated);
  // Only the second edit fails. Everything after it sees the first.
  edit.bind(ht::op::get, [](auto r) { CHECK(r.found && r.index == 3 && r.value == 4); })(key);
  edit.close();
  CHECK(fail_array != local);
  drain();
  CHECK(edit.done() && !edit.outcome());
  if (report) {
    CHECK(edit.outcome().execution_error == end.execution_error);
    CHECK(edit.outcome().callback_error == end.callback_error);
    CHECK(edit.outcome().submission_error == end.submission_error);
  } else
    end = edit.outcome();
  CHECK(!fail_array && end.execution_error && calls == 3);
  CHECK(bool(end.callback_error) == combined);
  CHECK(end.submission_error == (combined ? ht::rejection::unequal_columns : ht::rejection::none));
  CHECK(end.submitted == 4 && end.processed == 3 && end.delivered == (report ? 3u : 1u));
  // Each box is reused. None may carry the failure into a later reply.
  for (unsigned i = 0; i < 2; ++i) {
    auto later = t.prepare([](ht::completion c) noexcept { CHECK(c && c.processed == 1); });
    later.bind(ht::op::set)(key, i);
    later.close();
    drain();
  }
}

void optional_reconstruction() {
  ht::table<unsigned> t({.seed = 182, .workers = 2});
  std::vector<unsigned> keys(256, 22);
  unsigned delivered = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.submitted == keys.size() && c.delivered == keys.size());
    CHECK(c.processed == c.submitted && delivered == keys.size());
  });
  auto get = h.bind(ht::op::get,
                    [&](auto r) { CHECK(r.key == 22 && !r.found && r.index == delivered++); });
  // Only the optional producer cache allocates on this read.
  fail_array = true;
  get(keys);
  CHECK(!fail_array);
  h.close();
  while (t.pending()) {
    t.progress(0);
    t.progress(1);
  }
  auto s = t.stats();
  CHECK(s.observations && !s.reconstruction_bytes && !s.avoided);
}

int main() {
  registration_failure();
  interrupted_bucket(false);
  interrupted_bucket(true);
  automatic_failure();
  partial_handoff();
  for (unsigned seed = 1; seed <= 6; ++seed)
    waves(seed);
  first_storage(1);
  first_storage(2);
  for (bool report : {true, false}) {
    failed_packet(report, 3, true);
    failed_packet(report, 8);
    failed_packet(report, 1);  // The failing row starts a later execution turn.
  }
  // A rejected span, a failing write and a throwing result visitor
  // survive independently in the same completion.
  failed_packet(true, 1, false, true);
  optional_reconstruction();
}
