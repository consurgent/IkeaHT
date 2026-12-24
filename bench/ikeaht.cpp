// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include <ikea/ht.hpp>

#include "index.hpp"

namespace bench {
namespace {
namespace ht = ikea::ht;
// C++20 measurements can include revisions predating ht::span.
#ifdef __cpp_lib_span
using std::span;
#else
using ht::span;
#endif
struct IkeaHT final : Index {
  ht::table<Word, Word> table;
  Gate gate;
  bool settled = false;

  static ht::config options(const Shape& s) {
    ht::config c;
    c.initial_capacity = s.reserve;
    c.seed = s.seed;
    c.workers = s.workers;
    return c;
  }
  explicit IkeaHT(const Shape& s) : table(options(s)), gate(s.workers) {}

  // Every owner opens a handle before the first request and serves its
  // peers until the last answer, even with nothing of its own to submit.
  template <class F>
  void run(unsigned w, const Work& work, F submit) {
    auto h = table.prepare(w);
    const bool alone = table.workers() == 1 || table.frozen();
    if (!alone)
      gate();
    submit(h);
    h.close();
    work.tick(work.keys.size());
    while (alone ? !h.done() : table.pending()) {
      table.progress(w);
      work.tick(work.keys.size());
    }
    if (!alone)
      gate();
    auto end = h.outcome();
    check(end && end.processed == end.submitted, "incomplete IkeaHT operation");
  }

  void apply(unsigned w, Work& x) override {
    const auto keys = span<const Word>(x.keys), values = span<const Word>(x.values);
    auto send = [&](auto& bound, std::size_t i, std::size_t n) {
      n == 1 ? bound(keys[i]) : bound(keys.subspan(i, n));
    };
    run(w, x, [&](auto& h) {
      auto read = [out = x.out.data()](const auto& r) noexcept { out[r.index] = r.value; };
      auto increment = [](Word, bool, Word& v) noexcept { ++v; };
      auto submit = [&](auto bound) {
        x.each(1, [&](std::size_t i, std::size_t n) { send(bound, i, n); });
      };
      switch (x.verb) {
        case Verb::get:
          return submit(h.bind(ht::op::get, read));
        case Verb::add:
          return submit(h.bind(ht::op::modify, increment));
        case Verb::erase:
          return submit(h.bind(ht::op::erase));
        case Verb::set: {
          auto set = h.bind(ht::op::set);
          return x.each(1, [&](std::size_t i, std::size_t n) {
            n == 1 ? set(keys[i], values[i]) : set(keys.subspan(i, n), values.subspan(i, n));
          });
        }
        case Verb::mixed: {
          auto get = h.bind(ht::op::get, read);
          auto add = h.bind(ht::op::modify, increment);
          return x.each(1, [&](std::size_t i, std::size_t n) {
            x.adds(i) ? send(add, i, n) : send(get, i, n);
          });
        }
      }
    });
  }

  // An owner can run out of work before its peers admit the next
  // generation, so ask the whole table only between rounds.
  void settle(unsigned w, const Work& work) override {
    do {
      while (table.maintain(w))
        work.tick(work.keys.size());
      gate([&] { settled = table.settled(); });
    } while (!settled);
  }
  void scan(unsigned w, Pairs& output) override {
    run(w, {}, [&](auto& h) {
      if (!w)
        h.bind(ht::op::scan, [&](const auto& r) { output.emplace_back(r.key, r.value); })();
    });
  }
  void freeze() override { check(table.freeze(table.workers()), "the table did not freeze"); }
  std::size_t size() override { return table.size(); }
  std::size_t bytes() override { return table.stats().bytes(); }
};
}  // namespace
std::unique_ptr<Index> ikeaht(const Shape& s) {
  return std::make_unique<IkeaHT>(s);
}
}  // namespace bench
