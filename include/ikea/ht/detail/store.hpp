// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <random>
#include <utility>

#include "../types.hpp"
#include "control.hpp"
#include "generation.hpp"
#include "layout.hpp"
#include "packing.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
inline Word random_word() {
  std::random_device random;
  return (Word(random()) << 32) ^ random();
}

// A planner can observe an outlier count before a removal and the
// corresponding bin after it. Even an estimate widened to a whole word
// cannot justify storing bits already present in the address or ctrl.
inline Field suffix_field(Field estimate, Layout from, Layout to) {
  Word limit = ~Word{} >> (from.shift + Layout::fp_bits);
  unsigned delta = to.shift - from.shift;
  if (!delta && estimate.mask <= limit)
    return estimate;
  auto hi = std::min(estimate.base + estimate.mask, limit);
  return Field::pack({estimate.base >> delta, hi >> delta});
}

// One published generation for the table. The control gate serializes
// only its initial allocation and competing plans. Nobody holds it
// across user code, migration or a wait for another owner to progress.
class Store {
  std::mutex publication;
  std::atomic<Generation*> latest = nullptr;
  Layout initial;

  static void account(statistics& s, const Generation& g) {
    auto before = s.overflow_bytes;
    for (unsigned i = 0; i < g.layout.regions; ++i) {
      s.overflow_entries += g.at(i).size();
      s.overflow_bytes += g.at(i).bytes();
    }
    s.storage_bytes += g.front_bytes() + (s.overflow_bytes - before) + sizeof(g);
    s.ctrl_bytes += g.layout.groups() * sizeof(Ctrl);
    s.key_outliers += g.keys.outliers();
    s.value_outliers += g.values.outliers();
  }

 public:
  const Permutation mix;
  const Word salt;
  const bool map;
  Assignment placement;
  bool frozen = false;
  std::unique_ptr<Generation> current;
  alignas(64) std::atomic<size_t> sessions = 0;

  Store(config c, bool with_values)
      : initial(Layout::reserve(c.initial_capacity, c.workers)),
        mix(c.seed ? c.seed : random_word()),
        salt(random_word()),
        map(with_values),
        placement{c.workers, initial.regions} {}

  unsigned families() const noexcept {
    if (!current)
      return initial.regions;
    return current->source ? current->source->layout.regions : current->layout.regions;
  }

  // The assignment is fixed until the next externally synchronized
  // handoff. A frozen team has many potential readers and one view.
  void assign(Assignment next, bool read_only) noexcept {
    if (!current && initial.regions != next.period)
      initial = Layout(next.period, false);
    if (current && current->source)
      current->expect_owners(next.workers);
    placement = next;
    frozen = read_only;
  }

  Generation* observe() const noexcept {
    if (placement.workers == 1)
      return current.get();
    return latest.load(std::memory_order_acquire);
  }

  void start(Words codes, Words values) {
    std::lock_guard lock(publication);
    if (!current) {
      auto fmt = estimate(initial, mix, placement.workers, codes, values, map);
      current = std::make_unique<Generation>(initial, fmt, salt);
      latest.store(current.get(), std::memory_order_release);
    }
  }

  static bool pressure(const Generation& g) noexcept {
    auto n = g.population.load(std::memory_order_relaxed);
    return n > Word(g.layout.groups()) * Layout::target || g.keys.proposed_width(n) ||
           g.values.proposed_width(n);
  }

  bool review(Generation& g) {
    // A published generation cannot acquire another source. Once
    // settled it can only lose its place as the current generation.
    if (g.migrating())
      return false;
    std::unique_lock lock(publication, std::try_to_lock);
    if (!lock || current.get() != &g)
      return false;
    auto n = g.population.load(std::memory_order_relaxed);
    auto layout = g.layout;
    if (n > Word(layout.groups()) * Layout::target)
      layout = layout.next();
    auto k = suffix_field(g.keys.choose(g.packing.key, n), g.layout, layout);
    auto v = g.values.choose(g.packing.value, n, map ? 1 : 0);
    if (layout.buckets == g.layout.buckets && k.base == g.packing.key.base &&
        k.bytes == g.packing.key.bytes && v.base == g.packing.value.base &&
        v.bytes == g.packing.value.bytes)
      return false;
    auto next = std::make_unique<Generation>(layout, Packing(k, v), salt);
    next->source = std::move(current);
    next->expect_owners(placement.workers);
    current = std::move(next);
    latest.store(current.get(), std::memory_order_release);
    return true;
  }

  // Table-wide inspection requires quiescence. Live execution uses
  // only the generation published for the duration of a turn.
  size_t size() const noexcept {
    if (!current)
      return 0;
    auto n = current->population.load(std::memory_order_relaxed);
    if (current->source)
      n += current->source->population.load(std::memory_order_relaxed);
    return n;
  }
  statistics stats() const {
    statistics s;
    if (current) {
      auto& g = *current;
      account(s, g);
      s.capacity = g.layout.groups() * Layout::lanes;
      s.key_bytes = g.packing.key.bytes;
      s.value_bytes = g.packing.value.bytes;
      s.regions = g.layout.regions;
      s.half = g.layout.half();
      if (g.source) {
        account(s, *g.source);
        s.source_entries = g.source->population.load(std::memory_order_relaxed);
        s.migrating = true;
      }
    }
    return s;
  }
};
}  // namespace ikea::ht::detail
