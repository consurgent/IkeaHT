// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <ikea/ht.hpp>

#include "adapter.hpp"

namespace {
using namespace lab;
using namespace lab::slice;
namespace ht = ikea::ht;
struct Index {
  ht::table<Word, Word> t;
  template <class Submit>
  void call(size_t n, size_t results, Submit submit) {
    auto h = t.prepare();
    submit(h);
    h.close();
    while (!h.done())
      t.progress();
    auto end = h.outcome();
    check(end && end.submitted == n && end.delivered == results, "incomplete IkeaHT call");
  }
  explicit Index(const Input& w)
      : t({.initial_capacity = w.reserve, .seed = w.c.seed, .probe_width = w.c.probes}) {
    if (!w.prime())
      return;
    call(w.prime(), 0, [&](auto& h) {
      h.bind(ht::op::set)(Keys(w.keys).first(w.prime()), Keys(w.values).first(w.prime()));
    });
    if (!w.remove().empty())
      call(w.remove().size(), 0, [&](auto& h) { h.bind(ht::op::erase)(w.remove()); });
  }
  size_t settle() {
    size_t steps = 0;
    while (t.maintain())
      ++steps;
    check(t.settled(), "local storage still moving");
    return steps;
  }
  void apply(const Input& w, std::span<Word> results) {
    call(w.requests.size(), w.reads, [&](auto& h) {
      auto visit = [&](auto r) noexcept { results[r.index] = r.value; };
      auto increment = [](Word, bool, Word& v) noexcept { ++v; };
      if (w.c.task == "assign")
        w.assign(h.bind(ht::op::set));
      else if (w.c.task == "read") {
        auto get = h.bind(ht::op::get, visit);
        w.submit(get, w.requests);
      } else {
        auto add = h.bind(ht::op::modify, increment);
        if (w.c.task == "increment")
          w.submit(add, w.requests);
        else {
          auto get = h.bind(ht::op::get, visit);
          for (auto r : w.runs) {
            if (r.verb == Verb::read)
              w.submit(get, w.keys_for(r));
            else
              w.submit(add, w.keys_for(r));
          }
        }
      }
    });
  }
  Footprint state() const {
    auto s = t.stats();
    return {s.bytes(), Storage::describe(s), t.size()};
  }
  void readback(Keys keys, std::span<Word> output) {
    call(keys.size(), keys.size(), [&](auto& h) {
      h.bind(ht::op::get, [&](auto r) noexcept { output[r.index] = r.value; })(keys);
    });
  }
};
}  // namespace
void lab::slice::ikeaht(Trial& trial) {
  trial.measure<Index>();
}
