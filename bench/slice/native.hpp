// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "../competitors.hpp"
#include "adapter.hpp"

namespace lab::slice {
// All native maps see the same allocation hints and logical sequence of
// edits, including erasure of the primed subset. clear() can release a
// backing array or remove tombstones that the other maps still carry.
struct InOrder {
  static void each(auto&, const Input&, Run run, auto use) {
    for (size_t i = run.first; i != run.first + run.length; ++i)
      use(i);
  }
};

template <class Map, class Schedule = InOrder>
struct Native {
  std::atomic_size_t bytes{};
  Map t{MapAlloc(&bytes)};
  explicit Native(const Input& w) {
    t.reserve(w.reserve);
    for (size_t i = 0; i < w.prime(); ++i)
      t.try_emplace(w.keys[i], w.values[i]);
    for (auto k : w.remove())
      t.erase(k);
  }
  size_t settle() const { return 0; }
  void apply(const Input& w, std::span<Word> out) {
    for (auto run : w.runs) {
      switch (run.verb) {
        case Verb::read:
          Schedule::each(t, w, run, [&](size_t i, const auto&... token) {
            auto it = t.find(token..., w.requests[i]);
            out[i] = it == t.end() ? 0 : it->second;
          });
          break;
        case Verb::increment:
          Schedule::each(t, w, run, [&](size_t i, const auto&... token) {
            // The input generator increments only keys present at setup.
            ++t.find(token..., w.requests[i])->second;
          });
          break;
        case Verb::set:
          Schedule::each(t, w, run, [&](size_t i, const auto&... token) {
            t.insert_or_assign(token..., w.requests[i], w.operands[i]);
          });
          break;
      }
    }
  }
  Footprint state() const {
    return {bytes.load(), {.bytes = bytes.load(), .capacity = t.bucket_count()}, t.size()};
  }
  void readback(Keys keys, std::span<Word> values) const {
    for (size_t i = 0; i < keys.size(); ++i)
      values[i] = t.at(keys[i]);
  }
};

}  // namespace lab::slice
