// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <ikea/ht.hpp>
#include <random>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using Key = std::uint32_t;
using Value = std::uint64_t;
using Map = ht::table<Key, Value>;
using Model = std::unordered_map<Key, Value>;

// Even and odd keys have separate handles. Any interleaving is legal,
// but each handle must see exactly its own history, including on failure
// of a visitor. Keep the logical stream independent of the service schedule.
struct History {
  struct Before {
    Key key;
    Value value;
    bool found, delivered;
  };
  struct Rejected {};
  std::vector<Before> expected;
  bool reject = false;

  void answer(ht::result<Key, Value> r) {
    CHECK(r.index < expected.size());
    auto i = static_cast<std::size_t>(r.index);
    auto& e = expected[i];
    if (r.key != e.key || r.value != e.value || r.found != e.found || e.delivered) {
      std::fprintf(stderr, "index=%zu key=%u expected=%u duplicate=%d\n", i, unsigned(r.key),
                   unsigned(e.key), int(e.delivered));
      CHECK(false);
    }
    e.delivered = true;
    if (reject && r.index == 17)
      throw Rejected{};
  }
  void verify(ht::completion c) const {
    CHECK(c.submitted == expected.size() && c.processed == c.submitted &&
          c.delivered == c.submitted);
    CHECK(!c.execution_error && !c.scan_interrupted && bool(c) == !reject);
    CHECK(bool(c.callback_error) == reject);
    if (reject) {
      try {
        std::rethrow_exception(c.callback_error);
      } catch (Rejected) {}
    }
    for (auto e : expected)
      CHECK(e.delivered);
  }
};

void change(Map& table, Model& model, unsigned seed, unsigned phase, bool spans) {
  std::mt19937 input(seed + phase);
  std::mt19937 schedule(seed ^ (table.workers() << 9) ^ table.stats().regions ^ unsigned(spans));
  auto route = table.routing();
  History history[2];
  if (phase == 1 || phase == 2)
    history[phase - 1].reject = true;
  auto a = table.prepare(), b = table.prepare();
  CHECK(!table.freeze() && !table.resize_shards(1));
  auto bindings = [&](auto& h, History& record) {
    auto before = [&](auto row) { record.answer(row); };
    return std::tuple{
        h.bind(ht::op::get, before), h.bind(ht::op::set, before), h.bind(ht::op::erase, before),
        h.bind(ht::op::combine, [](Key, bool, Value& v, Value x) noexcept { v += x; }, before)};
  };
  auto even = bindings(a, history[0]), odd = bindings(b, history[1]);
  std::vector<std::thread> peers;
  for (unsigned i = 1; i < table.workers(); ++i)
    peers.emplace_back([&, i] {
      while (table.pending())
        if (!table.progress(i))
          std::this_thread::yield();
    });

  Key next[2] = {};
  std::array<Key, 311> keys{};
  std::array<Value, 311> values{};
  for (unsigned run = 0; run < (phase ? 315 : 752); ++run) {
    // Both streams start each update phase with a long, highly redundant
    // read. Larger waves can reconstruct it, smaller waves execute it all.
    bool hot = phase && run < 2;
    auto stream = phase && !hot ? unsigned(input() % 2) : run % 2;
    auto& [get, set, erase, combine] = stream ? odd : even;
    auto& pending = history[stream].expected;
    const auto first = pending.size();
    unsigned op = hot ? 0 : phase ? unsigned(input() % 4) : 1;
    auto n = hot ? keys.size() : phase ? 1 + input() % keys.size() : 155;
    Key domain = hot || run % 7 == 0 ? 8 : 90001;
    for (std::size_t j = 0; j < n; ++j) {
      auto k = 2 * (phase ? Key(input() % domain) : next[stream]++) + stream;
      auto x = input() % 91 + (phase == 2 && j % 19 == 0 ? Value{1} << 53 : 0);
      keys[j] = k;
      values[j] = x;
      auto it = model.find(k);
      pending.push_back({k, it == model.end() ? 0 : it->second, it != model.end(), false});
      if (op == 1)
        model[k] = x;
      else if (op == 2)
        model.erase(k);
      else if (op == 3)
        model[k] += x;
    }
    if (spans) {
      std::span<const Key> ks(keys.data(), n);
      std::span<const Value> xs(values.data(), n);
      auto start = op == 0   ? get(ks)
                   : op == 1 ? set(ks, xs)
                   : op == 2 ? erase(ks)
                             : combine(ks, xs);
      CHECK(start == first);
    } else {
      for (std::size_t j = 0; j < n; ++j) {
        auto k = keys[j];
        auto index = op == 0   ? get(k)
                     : op == 1 ? set(k, values[j])
                     : op == 2 ? erase(k)
                               : combine(k, values[j]);
        CHECK(index == first + j);
      }
    }
    for (auto turns = schedule() % 4; turns; --turns)
      table.progress();
  }
  b.close();
  a.close();
  while (table.pending())
    if (!table.progress())
      std::this_thread::yield();
  for (auto& worker : peers)
    worker.join();
  CHECK(table.routing() == route && table.size() == model.size());
  history[0].verify(a.outcome());
  history[1].verify(b.outcome());
}

void exercise(unsigned seed, unsigned wave, unsigned box, bool spans) {
  Model model;
  Map t({.seed = seed, .probe_width = wave, .box_capacity = box, .credits = 2});
  for (unsigned phase = 0; phase < 4; ++phase) {
    unsigned owners[] = {1, 3, 2, 1};
    std::fprintf(stderr, "seed=%u wave=%u box=%u spans=%d phase=%u workers=%u\n", seed, wave, box,
                 int(spans), phase, owners[phase]);
    CHECK(t.resize_shards(owners[phase]));
    change(t, model, seed, phase, spans);
    for (unsigned n = 0; !t.settled(); ++n) {
      CHECK(n < 100000);
      for (unsigned i = 0; i < t.workers(); ++i)
        t.maintain(i);
    }
  }
  CHECK(t.freeze(2));
  auto h = t.prepare(1);
  auto scan = h.bind(ht::op::scan, [&](auto row) {
    auto found = model.find(row.key);
    CHECK(found != model.end() && row.found && found->second == row.value);
    model.erase(found);
  });
  scan();
  h.close();
  while (!h.done())
    t.progress(1);
  CHECK(h.outcome() && h.outcome().delivered == t.size() && model.empty());
}

int main(int argc, char** argv) {
  unsigned seed = 724839u;
  if (argc > 1) {
    std::string_view arg(argv[1]);
    auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), seed);
    CHECK(argc == 2 && parsed.ec == std::errc{} && parsed.ptr == arg.data() + arg.size() && seed);
  }
  for (bool spans : {false, true}) {
    exercise(seed, 17, 7, spans);
    exercise(seed, 256, 128, spans);
  }
}
