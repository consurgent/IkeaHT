// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// The central promise. Whatever the types, teams, growth, failures and
// timing, the requests of a handle act as if they ran one at a time in the
// order submitted, and the table ends up holding the result.
//
// A trial draws everything from its seed. Several streams run at once, each
// on its own keys. Record every answer, then replay each stream against an
// ordinary map. At the end, check that the trials between them reached every
// state worth reaching. Run build/test-model SEED to repeat one trial.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <ikea/ht.hpp>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using namespace ht::detail;
using Model = std::unordered_map<Word, Word>;
using Random = std::mt19937_64;

// While armed, one in three of this thread's allocations fails.
thread_local bool armed = false;
struct Faults {
  bool before;
  explicit Faults(bool on) : before(std::exchange(armed, on)) {}
  ~Faults() { armed = before; }
};
void* operator new(size_t n) {
  thread_local Random random(1);
  void* p = armed && random() % 3 == 0 ? nullptr : std::malloc(n ? n : 1);
  if (!p)
    throw std::bad_alloc();
  return p;
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
// Sanitizer runtimes can provide a separate nonthrowing allocator.
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
  try {
    return ::operator new(n);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
// Keep the free out of the caller so GCC can check mismatched allocation
// and deletion there. GCC 8 rejects noinline on the delete overload itself.
[[gnu::noinline]] static void release_memory(void* p) noexcept {
  std::free(p);
}
void operator delete(void* p) noexcept {
  release_memory(p);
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
void operator delete[](void* p, const std::nothrow_t&) noexcept {
  ::operator delete(p);
}
// A setup call that fails leaves nothing behind, so it can be repeated.
template <class F>
auto insist(bool faults, F setup) {
  while (true)
    try {
      Faults library(faults);
      return setup();
    } catch (const std::bad_alloc&) {}
}

// The states that the trials have to visit, and how often they did.
std::map<std::string, std::atomic<unsigned>> reached;
void reach(const char* state, bool now) {
  if (now)
    ++reached.at(state);
}
thread_local unsigned here;  // The worker this thread is driving.

struct Tiny {
  unsigned char bytes[3];
};
template <class T>
constexpr Word limit = ones(8 * sizeof(T));
template <>
constexpr Word limit<void> = 0;

// Every stream may tally on a few keys that they all share.
enum Op { get, set, erase, modify, combine, tally, scan };
using Entry = std::optional<Word>;
Entry edited(Op op, Entry before, Word key, Word operand, Word mask) {
  auto next = before.value_or(0) + (op == modify ? key % 16 + 1 : operand);
  if (op == get)
    return before;
  if (op == erase || (op == modify && !mask && before) || (op == combine && next % 7 == 0))
    return {};
  return (op == set ? operand : next) & mask;
}

template <class K, class V>
struct Stream {
  static constexpr bool map = !std::is_void_v<V>;
  using Operand = std::conditional_t<map, V, K>;
  using Result = ht::result<K, V>;
  struct Row {
    Op op;
    Word key, operand, value = 0;
    bool silent = false, answered = false, found = false;
  };
  struct Walk {
    size_t stop;
    std::vector<Record> seen;
  };
  ht::table<K, V>& table;
  const ht::span<const Word> keys, common;
  const unsigned worker;
  const bool faults;
  const Word origin;
  Random random;
  unsigned turns = unsigned(random() % 40), style = unsigned(random() % 3);
  Op habit = std::array{set, set, set, erase, scan}[random() % 5];

  std::vector<Row> rows;
  std::map<size_t, Walk> walks;
  size_t delivered = 0, throws = SIZE_MAX, closes = SIZE_MAX;
  bool rejected = false, closed = false;
  std::weak_ptr<int> callable;
  std::optional<ht::completion> end;
  std::optional<ht::handle<K, V>> handle;
  std::array<std::function<void(std::vector<Row>, bool single)>, scan> submit;

  Stream(ht::table<K, V>& t, ht::span<const Word> keys, ht::span<const Word> common,
         unsigned worker, bool faults, Word origin, Word seed)
      : table(t),
        keys(keys),
        common(common),
        worker(worker),
        faults(faults),
        origin(origin),
        random(seed) {
    if (random() % 4 == 0)
      throws = random() % 3000;
    if (random() % 4 == 0)
      closes = random() % 3000;
    handle = insist(faults, [&] {
      return table.prepare(worker, [this](ht::completion c) noexcept {
        CHECK(!end && here == this->worker && callable.expired());
        end = c;
      });
    });
    auto token = std::make_shared<int>();
    callable = token;
    auto visit = [this, token](Result r) { answer(r); };
    install(get, false, [&] { return handle->bind(ht::op::get, visit); });
    if (table.frozen())
      return;
    // Failed requests are the ones without an answer, so watch for them.
    auto both = [&](Op op, auto... bind) {
      if (!faults && random() % 3 == 0)
        install(op, true, [&] { return handle->bind(bind...); });
      else
        install(op, false, [&] { return handle->bind(bind..., visit); });
    };
    both(set, ht::op::set);
    both(erase, ht::op::erase);
    auto route = table.routing();
    if constexpr (map) {
      auto change = [route](Op op, K key, bool found, V& value, Word operand) noexcept {
        CHECK(route(key) == here && (found || !bits(value)));
        auto before = found ? Entry(bits(value)) : Entry();
        auto after = edited(op, before, bits(key), operand, limit<V>);
        value = object<V>(after.value_or(0));
        return after ? ht::modify_action::keep : ht::modify_action::erase;
      };
      both(modify, ht::op::modify,
           [=](K k, bool f, V& v) noexcept { return change(modify, k, f, v, 0); });
      both(combine, ht::op::combine,
           [=](K k, bool f, V& v, V x) noexcept { return change(combine, k, f, v, bits(x)); });
      both(tally, ht::op::combine,
           [=](K k, bool f, V& v, V x) noexcept { change(tally, k, f, v, bits(x)); });
    } else
      both(modify, ht::op::modify, [route](K key, bool found) noexcept {
        CHECK(route(key) == here);
        return !found;
      });
  }

  static Word value(const Result& r) {
    if constexpr (map)
      return bits(r.value);
    else
      return 0;
  }
  void deliver() {
    CHECK(!end && here == worker);
    if (delivered == closes && !closed) {
      closed = true;
      handle->close();
    }
    if (delivered++ == throws)
      throw std::runtime_error("visitor");
  }
  void answer(const Result& r) {
    Faults harness(false);
    auto& row = rows.at(size_t(r.index));
    CHECK(!row.answered && !row.silent && row.key == bits(r.key));
    row.answered = true;
    row.found = r.found;
    row.value = value(r);
    deliver();
  }

  // Submit one span or a request at a time. Copies of a binding and
  // different bindings all extend the same sequence.
  template <class F>
  void install(Op op, bool silent, F bind) {
    auto issue = insist(faults, bind);
    submit[op] = [this, silent, issue, copy = issue](std::vector<Row> batch, bool single) {
      constexpr bool paired = std::is_invocable_v<decltype(issue), K, Operand>;
      std::vector<K> k;
      std::vector<Operand> v;
      for (auto& row : batch) {
        row.silent = silent;
        k.push_back(object<K>(row.key));
        v.push_back(object<Operand>(row.operand));
      }
      auto call = [&](auto& f, auto... column) {
        Faults library(faults);
        return f(column...);
      };
      if (single) {
        for (size_t i = 0; i < batch.size() && !closed; ++i) {
          rows.push_back(batch[i]);
          if constexpr (paired)
            CHECK(call(i % 2 ? copy : issue, k[i], v[i]) == rows.size() - 1);
          else
            CHECK(call(i % 2 ? copy : issue, k[i]) == rows.size() - 1);
        }
        return;
      }
      auto first = rows.size();
      ht::span<const K> ks(k);
      ht::span<const Operand> vs(v);
      if constexpr (paired)
        if (random() % 16 == 0 && !k.empty()) {
          rejected = true;
          CHECK(call(issue, ks, vs.first(vs.size() - 1)) == ht::no_index);
        }
      rows.insert(rows.end(), batch.begin(), batch.end());
      if constexpr (paired)
        CHECK(call(copy, ks, vs) == first);
      else
        CHECK(call(copy, ks) == first);
    };
  }

  void walk() {
    auto& w = walks[rows.size()];
    w.stop = random() % 3 ? SIZE_MAX : 1 + random() % 300;
    auto go = insist(faults, [&] {
      return handle->bind(ht::op::scan, [this, &w, index = rows.size()](Result r) {
        Faults harness(false);
        CHECK(r.index == index && r.found && w.seen.size() < w.stop);
        w.seen.push_back({bits(r.key), value(r)});
        deliver();
        return w.seen.size() == w.stop ? ht::scan_action::stop : ht::scan_action::next;
      });
    });
    rows.push_back({scan, 0, 0});
    Faults library(faults);
    CHECK(go() == rows.size() - 1);
  }

  // Take one turn. Returns false once the stream has nothing more to submit.
  bool step() {
    auto draw = random();
    if (closed || !turns--) {
      closed = true;
      // A handle can also move or go before its answers arrive.
      if (draw % 3 == 0) {
        auto moved = std::move(*handle);
        handle = std::move(moved);
      } else if (draw % 3 == 1)
        handle.reset();
      if (handle)
        handle->close();
      return false;
    }
    if (draw % 5 == 0)
      insist(faults, [&] { return table.maintain(worker); });
    auto op = draw % 25 == 1 ? scan : table.frozen() ? get : Op(draw % scan);
    if (op == scan) {
      walk();
      return true;
    }
    // Some streams fill the table and some drain it.
    if (draw % 4 && habit != scan)
      op = habit;
    if (!submit[op])
      op = get;
    const auto& from = op == tally ? common : keys;
    const size_t sizes[] = {random() % 3, random() % 700, from.size() / 3};
    const size_t domain = random() % 4 ? from.size() : std::min<size_t>(from.size(), 8);
    const auto start = random() % from.size();
    const bool ordered = random() % 2;
    std::vector<Row> batch(sizes[random() % 3]);
    for (size_t i = 0; i < batch.size(); ++i) {
      auto x = style == 0 ? random() % 100 : style == 1 ? (rows.size() + i) << 8 : random();
      batch[i] = {op, from[(ordered ? start + i : random()) % domain], (origin + x) & limit<V>};
    }
    submit[op](std::move(batch), random() % 2);
    return true;
  }

  // Run the requests again, one at a time, on what the table held before.
  void replay(Model& model, Model& totals) {
    if (rows.empty() && !handle) {
      CHECK(!end && callable.expired());  // Released without ever being used.
      return;
    }
    CHECK(end);
    const auto& c = *end;
    size_t lost = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& r = rows[i];
      if (r.op == scan) {
        const auto& w = walks.at(i);
        size_t mine = 0;
        Model seen;
        for (auto x : w.seen) {
          CHECK(seen.emplace(x.code, x.value).second);
          if (auto p = model.find(x.code); p != model.end()) {
            CHECK(p->second == x.value);
            ++mine;
          }
        }
        // Only an interruption or a stop can hide one of our own keys.
        const bool stopped = w.seen.size() == w.stop;
        CHECK(stopped || mine == model.size() || c.scan_interrupted);
        CHECK(c.scan_stopped || !stopped);
      } else if (!r.answered && !r.silent)
        ++lost;  // It failed, so it must have changed nothing.
      else if (r.op == tally)
        totals[r.key] = (totals[r.key] + r.operand) & limit<V>;
      else {
        auto p = model.find(r.key);
        auto before = p == model.end() ? Entry() : Entry(p->second);
        CHECK(r.silent || (r.found == before.has_value() && r.value == before.value_or(0)));
        if (auto after = edited(r.op, before, r.key, r.operand, limit<V>))
          model[r.key] = *after;
        else if (before)
          model.erase(p);
      }
    }
    const auto unfinished = c.submitted - c.processed;
    CHECK(c.submitted == rows.size() && c.delivered == delivered);
    CHECK(unfinished >= lost + c.scan_interrupted);
    CHECK(unfinished <= lost + (c.scan_interrupted ? walks.size() : 0));
    CHECK(bool(c.execution_error) == (lost != 0) && (faults || !lost));
    CHECK(bool(c.callback_error) == (delivered > throws));
    CHECK((c.submission_error == ht::rejection::unequal_columns) == rejected);
    CHECK(bool(c) == !(unfinished || delivered > throws || rejected));
    if (handle)
      CHECK(handle->done() && handle->outcome().delivered == delivered);
    reach("a request failed alone", lost && lost < rows.size() / 2);
    reach("a scan was interrupted", c.scan_interrupted);
    reach("a scan was stopped", c.scan_stopped);
    reach("a visitor threw", delivered > throws);
    reach("a visitor closed its handle", delivered > closes);
    reach("a handle went before its answers", !handle);
  }
};

template <class K, class V>
struct Trial {
  Random random;
  const bool faults = random() % 3 == 0;
  const size_t streams = 1 + random() % 6, size = pick<size_t>({20, 3000, 80000, 200000});
  const ht::config config = [&] {
    ht::config c;
    c.initial_capacity = pick<size_t>({0, 0, size / 3, size});
    c.seed = random() | 1;
    c.probe_width = pick({1u, 3u, 17u, 64u, 256u, 256u});
    c.workers = pick({1u, 1u, 2u, 3u, 4u});
    // Include the first word and the first flag on a new cache line.
    c.box_capacity = pick({1u, 7u, 9u, 65u, 128u, 256u});
    c.credits = pick({2u, 4u});
    return c;
  }();
  const Word origin = pick<Word>({0, 0, Word(5) << 40});  // Values can all lie far from zero.
  ht::table<K, V> table{config};
  std::vector<std::vector<Word>> keys{streams};
  std::vector<Word> common;
  std::vector<Model> models{streams};
  Model totals;
  unsigned stage = 1 << 30;

  explicit Trial(unsigned seed) : random(seed) {
    // Consecutive, scattered, shifted, or crowded into few buckets with
    // equal fingerprints.
    const Permutation mix(config.seed);
    const auto shape = random() % 4;
    std::unordered_map<Word, bool> seen;
    for (Word i = 0; i < size; ++i) {
      auto crowded = (i % 16 * 60) | (i % 3 << 13) | (i / 48 << 24);
      Word shapes[] = {i, scatter(i), i << 20, mix.key(crowded)};
      auto k = shapes[shape] & limit<K>;
      if (seen.emplace(k, true).second)
        common.size() < 5 ? common.push_back(k) : keys[i % streams].push_back(k);
    }
    for (auto& some : keys)
      if (some.empty())
        some.push_back(scatter(keys.size() + (&some - &keys[0])) & limit<K>);
    for (unsigned phase = 0; phase < 6; ++phase) {
      run();
      verify();
      for (auto n = random() % 4; n--;)
        change();
    }
  }
  template <class T>
  T pick(std::initializer_list<T> from) {
    return from.begin()[random() % from.size()];
  }

  // One thread per worker. Each drives its own streams in random turns,
  // then serves the others until everybody has finished.
  void run() {
    using Clock = std::chrono::steady_clock;
    std::vector<std::unique_ptr<Stream<K, V>>> live(streams);
    std::atomic<unsigned> submitting = table.workers(), serving = table.workers();
    std::vector<std::thread> threads;
    std::vector<unsigned> workers(streams);
    for (auto& w : workers)
      w = unsigned(random() % table.workers());
    for (unsigned w = 0; w < table.workers(); ++w)
      threads.emplace_back([&, w, random = Random(random())]() mutable {
        here = w;
        std::vector<Stream<K, V>*> mine;
        for (size_t i = 0; i < streams; ++i)
          if (workers[i] == w) {
            live[i] =
                std::make_unique<Stream<K, V>>(table, keys[i], common, w, faults, origin, random());
            mine.push_back(live[i].get());
          }
        while (!mine.empty()) {
          auto i = random() % mine.size();
          if (!mine[i]->step())
            mine.erase(mine.begin() + i);
        }
        --submitting;
        while (submitting || table.pending()) {
          Faults library(faults);
          if (!table.progress(w))
            std::this_thread::yield();
        }
        --serving;
      });
    for (auto deadline = Clock::now() + std::chrono::seconds(60); serving;) {
      CHECK(Clock::now() < deadline);
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    for (auto& t : threads)
      t.join();
    for (size_t i = 0; i < streams; ++i)
      live[i]->replay(models[i], totals);
  }

  // A scan of the whole table, or one of each worker's share.
  void verify() {
    Model held, expected = totals;
    for (auto& m : models)
      expected.insert(m.begin(), m.end());
    const bool share = random() % 2;
    std::vector<ht::handle<K, V>> handles;
    for (unsigned w = 0; w < (share ? table.workers() : 1); ++w) {
      auto h = table.prepare(w);
      h.bind(ht::op::scan, [&](auto r) {
        CHECK(held.emplace(bits(r.key), Stream<K, V>::value(r)).second);
      })(share ? ht::scan_scope::partition : ht::scan_scope::all);
      h.close();
      handles.push_back(std::move(h));
    }
    while (table.pending())
      for (unsigned w = 0; w < table.workers(); ++w)
        table.progress(w);
    for (auto& h : handles)
      CHECK(h.outcome());
    CHECK(held == expected && table.size() == held.size());

    auto s = table.stats();
    reach("the table grew under requests", s.regions * 2 + s.half > stage);
    stage = s.regions * 2 + s.half;
    reach("a migration outlived the requests", s.source_entries);
    reach("a worker stalled", s.stalled_workers);
    reach("keys left the packed field", s.key_outliers);
    reach("values left the packed field", s.value_outliers);
    reach("repeated reads were merged", s.avoided);
    reach("repeated reads were merged across a team", s.avoided && s.reconstruction_bytes);
    reach("a producer waited for credit", s.waits);
    reach("a frozen team shared the table", table.frozen() && table.workers() > 1);
  }

  // Settle partly or fully, then ask for another team. Refusals and
  // failures leave the current one as it was.
  void change() {
    for (auto n = pick({0, 1, 9, 1 << 30}); n && !table.settled(); --n)
      insist(faults, [&] { return table.maintain(unsigned(random() % table.workers())); });
    const auto s = table.stats();
    const bool frozen = table.frozen(), settled = table.settled();
    const bool freeze = random() % (settled && !frozen ? 3 : 5) == 0;
    const unsigned n = 1 + random() % 4, before = table.workers();
    const bool possible = freeze && frozen ? n == before
                          : freeze         ? settled
                                           : !s.retiring_transport_bytes && n <= table.max_shards();
    std::optional<bool> done;
    try {
      Faults library(faults);
      done = freeze ? table.freeze(n) : frozen ? table.unfreeze(n) : table.resize_shards(n);
    } catch (const std::bad_alloc&) {}
    CHECK(done.value_or(possible) == possible);
    CHECK(table.workers() == (done.value_or(false) ? n : before));
    CHECK(table.frozen() == (done.value_or(false) ? freeze : frozen));
    reach("a change of team failed", !done);
    reach("a change of team was refused", done && !possible);
    reach("owners changed during a migration", done && possible && s.source_entries && n != before);
    reach("a frozen table took edits again", done && possible && frozen && !freeze);
  }
};

void trial(unsigned seed) {
  static unsigned running;
  running = seed;
  std::signal(SIGABRT, [](int) { std::fprintf(stderr, "in trial %u\n", running); });
  switch (seed % 4) {
    case 0:
      return void(Trial<Word, Word>(seed));
    case 1:
      return void(Trial<unsigned, float>(seed));
    case 2:
      return void(Trial<double, void>(seed));
    default:
      return void(Trial<Tiny, uint16_t>(seed));
  }
}

int main(int argc, char** argv) {
  for (auto state :
       {"a request failed alone", "a scan was interrupted", "a scan was stopped", "a visitor threw",
        "a visitor closed its handle", "a handle went before its answers",
        "the table grew under requests", "a migration outlived the requests", "a worker stalled",
        "keys left the packed field", "values left the packed field", "repeated reads were merged",
        "repeated reads were merged across a team", "a producer waited for credit",
        "a frozen team shared the table", "owners changed during a migration",
        "a frozen table took edits again", "a change of team was refused",
        "a change of team failed"})
    reached.try_emplace(state, 0u);
  if (argc > 1) {
    trial(unsigned(std::atoi(argv[1])));
    return 0;
  }
  // Thread timing decides some of these. Go on if one is still missing.
  auto missing = [] {
    return std::any_of(reached.begin(), reached.end(),
                       [](auto& state) { return state.second == 0; });
  };
  for (unsigned seed = 1; seed <= 100 || (missing() && seed <= 500); ++seed)
    trial(seed);
  for (auto& [state, times] : reached)
    std::fprintf(stderr, "%5u × %s\n", unsigned(times), state.c_str());
  CHECK(!missing());
}
