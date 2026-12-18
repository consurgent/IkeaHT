// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <atomic>
#include <boost/unordered/concurrent_flat_map.hpp>
#include <boost/unordered/unordered_flat_map.hpp>
#include <functional>
#include <memory>
#include <stdexcept>

#include "engine.hpp"

namespace lab {
// Count the actual block requests, including Boost's control storage.
template <class T>
struct MeasuredAllocator {
  using value_type = T;
  std::atomic_size_t* count;
  explicit MeasuredAllocator(std::atomic_size_t* bytes) : count(bytes) {}
  template <class U>
  MeasuredAllocator(const MeasuredAllocator<U>& x) : count(x.count) {}
  T* allocate(size_t n) {
    auto p = std::allocator<T>{}.allocate(n);
    *count += n * sizeof(T);
    return p;
  }
  void deallocate(T* p, size_t n) noexcept {
    *count -= sizeof(T) * n;
    std::allocator<T>{}.deallocate(p, n);
  }
  bool operator==(const MeasuredAllocator&) const = default;
};
using MapAlloc = MeasuredAllocator<std::pair<const Word, Word>>;
using Flat =
    boost::unordered_flat_map<Word, Word, boost::hash<Word>, std::equal_to<Word>, MapAlloc>;
using Concurrent =
    boost::concurrent_flat_map<Word, Word, boost::hash<Word>, std::equal_to<Word>, MapAlloc>;
// Bulk cvisit reports matches without positions. Boost 1.90 emits them
// in input order. Reconstruct missing entries on the clock, then check
// the complete result independently. A different order is unsupported.
inline void lookup(const Concurrent& table, std::span<const Word> keys, Word* out, unsigned window,
                   bool all_present = false) {
  if (window == 1) {
    for (auto k : keys) {
      Word value = 0;
      table.cvisit(k, [&](const auto& p) { value = p.second; });
      *out++ = value;
    }
    return;
  }
  while (!keys.empty()) {
    auto part = keys.first(std::min<size_t>(window, keys.size()));
    keys = keys.subspan(part.size());
    if (all_present) {
      // Graph targets all have rows. The frontier needs every row
      // exactly once per edge and has no ordering requirement.
      auto n = table.cvisit(part.begin(), part.end(), [&](const auto& p) { *out++ = p.second; });
      if (n != part.size())
        throw std::runtime_error("missing target row in Boost cvisit");
      continue;
    }
    auto next = part.begin();
    table.cvisit(next, part.end(), [&](const auto& p) {
      while (next != part.end() && *next != p.first) {
        *out++ = 0;
        ++next;
      }
      if (next == part.end())
        throw std::runtime_error("unexpected Boost cvisit order");
      *out++ = p.second;
      ++next;
    });
    out = std::fill_n(out, part.end() - next, 0);
  }
}
}  // namespace lab
