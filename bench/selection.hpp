// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <memory>
#include <span>
#include <vector>

#include "engine.hpp"

namespace lab {
// Whole-operator input. A zero-length predicate means all rows pass.
// Both deferred callers issue directly for individuals and pay to gather
// a scratch column for spans over selected rows.
struct Selection {
  std::span<const Word> keys;
  std::span<const std::uint8_t> pass;
  unsigned window;
  bool buffered = false;
  // Both deferred callers use the same compiled predicate loop.
  // Its placement alone can dominate a highly selective join.
  [[gnu::noinline]] void gather(std::vector<Word>& selected, size_t i, size_t n) const {
    selected.clear();
    for (size_t j = i; j < i + n; ++j)
      if (pass[j])
        selected.push_back(keys[j]);
  }
  template <class Visit>
  void each(Visit visit) const {
    if (pass.empty()) {
      for (auto key : keys)
        visit(key);
    } else {
      for (size_t i = 0; i < keys.size(); ++i)
        if (pass[i])
          visit(keys[i]);
    }
  }
  template <class Lookup>
  void submit(Lookup& lookup) const {
    if (buffered) {
      // Fill by surviving rows. A window of input events may have few
      // survivors, so retain the partial buffer across those boundaries.
      auto rows = std::make_unique_for_overwrite<Word[]>(std::min<size_t>(window, keys.size()));
      unsigned used = 0;
      each([&](Word key) {
        rows[used++] = key;
        if (used == window) {
          lookup(std::span<const Word>(rows.get(), used));
          used = 0;
        }
      });
      if (used)
        lookup(std::span<const Word>(rows.get(), used));
      return;
    }
    if (window == 1) {
      each([&](Word key) { lookup(key); });
      return;
    }
    std::vector<Word> selected;
    if (!pass.empty())
      selected.reserve(std::min<size_t>(window, keys.size()));
    for (size_t i = 0; i < keys.size(); i += window) {
      auto n = std::min<size_t>(window, keys.size() - i);
      if (pass.empty()) {
        lookup(keys.subspan(i, n));
      } else {
        gather(selected, i, n);
        if (!selected.empty())
          lookup(selected);
      }
    }
  }
};
struct Total {
  Word hits = 0, sum = 0;
  void add(Word value) noexcept {
    hits += value != 0;
    sum += value;
  }
  bool operator==(const Total&) const = default;
};
}  // namespace lab
