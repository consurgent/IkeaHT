// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>

#include "packing.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// Widen to a nested interval. Preserve aligned prefixes when possible.
// A range crossing a prefix boundary needs slack on both sides.
inline Field wider(Field a) {
  assert(a.bytes < 8);
  Word mask = ones(8 * (a.bytes + 1));
  Word base = a.base & ~mask;
  if (a.base - base > mask - a.mask) {
    auto spare = (mask - a.mask) / 2;
    base = std::min(a.base - std::min(a.base, spare), ~mask);
  }
  return {base, mask, a.bytes + 1};
}

// Each outlier contributes once, in the first wider interval that
// admits it. Moving a value within the same class costs no count update.
// Only rare-path writers and generation planning touch these cache lines.
class Census {
#if IKEAHT_CXX20
  std::array<std::atomic<size_t>, 8> bins{};
#else
  // Before C++20 a default-constructed atomic has no initialized value.
  std::array<std::atomic<size_t>, 8> bins{0, 0, 0, 0, 0, 0, 0, 0};
#endif
  std::atomic<size_t> count{0};
  std::atomic<Word> low{~Word{}}, high{0};
  static constexpr auto relaxed = std::memory_order_relaxed;
  static unsigned width(Field f, Word x) noexcept {
    if (f.fits(x))
      return 0;
    do
      f = wider(f);
    while (!f.fits(x));
    return f.bytes;
  }
  void observe(Word x) noexcept {
    auto a = low.load(relaxed);
    while (x < a && !low.compare_exchange_weak(a, x, relaxed)) {}
    auto b = high.load(relaxed);
    while (x > b && !high.compare_exchange_weak(b, x, relaxed)) {}
  }

 public:
  size_t outliers() const noexcept { return count.load(relaxed); }
  void change(Field f, Word before, Word after) noexcept {
    unsigned from = width(f, before), to = width(f, after);
    if (to)
      observe(after);
    if (from == to)
      return;
    if (from)
      bins[from - 1].fetch_sub(1, relaxed);
    if (to)
      bins[to - 1].fetch_add(1, relaxed);
    if (!from)
      count.fetch_add(1, relaxed);
    if (!to)
      count.fetch_sub(1, relaxed);
  }
  // Zero means keep the current interval. Find the smallest width
  // that puts the remaining exceptions within budget. If that would
  // absorb less than one budget of live records, wait. A few rows at
  // the threshold justify neither a migration nor another whole byte.
  unsigned proposed_width(size_t n) const noexcept {
    auto budget = std::max<size_t>(64, n / 24);
    auto live = outliers();
    if (live <= budget)
      return 0;
    size_t covered = 0;
    for (unsigned i = 0; i < bins.size(); ++i) {
      covered += bins[i].load(relaxed);
      if (covered >= live - budget)
        return covered >= budget ? i + 1 : 0;
    }
    return 0;  // A concurrent edit changed the counts. Try again on the next turn.
  }
  Field choose(Field f, size_t n, unsigned minimum = 0) const {
    auto bytes = proposed_width(n);
    if (!bytes)
      return f;
    while (f.bytes < bytes)
      f = wider(f);
    // A very small first sample can land in a completely different
    // interval. Change the base only if nearly all entries disagree.
    // Racing observations may affect the next packing, never equality.
    if (n && outliers() >= n - n / 100) {
      Range r{low.load(relaxed), high.load(relaxed)};
      if (r.lo <= r.hi) {
        auto alternative = Field::pack(r, minimum);
        if (alternative.bytes < f.bytes)
          return alternative;
      }
    }
    return f;
  }
};
}  // namespace ikea::ht::detail
