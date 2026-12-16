// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <bit>
#include <type_traits>
#include <utility>

#include "execute.hpp"
#include "generation.hpp"
#include "layout.hpp"
#include "overflow.hpp"
#include "store.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
enum class Fragment : uint8_t { more, last, interrupted };

// Indices survive a yield. The owner checks the version before
// resuming. Limit both rows and empty ctrl inspected per turn.
struct Cursor {
  Word version = 0;
  unsigned region = 0;
  size_t group = 0;
  unsigned lane = 0;
  bool second = false;
  bool read(const Generation& g, Stripes owned, Wave& out, unsigned limit) {
    auto buckets = g.layout.buckets;
    region = std::max(region, owned.first);
    unsigned groups = 64;
    while (region < g.layout.regions && groups--) {
      auto& back = g.at(region);
      group = std::max(group, size_t(g.range(region).prefix));
      if (group >= buckets + back.group_count()) {
        group = 0;
        region = owned.next(region);
        continue;
      }
      bool front = group < buckets;
      unsigned bucket = region * buckets + unsigned(group);
      unsigned mask = front ? g.occupied(bucket) : back.occupied(group - buckets);
      mask &= ~0u << lane;
      for (; mask; mask &= mask - 1) {
        lane = unsigned(std::countr_zero(mask));
        if (out.size == limit)
          return false;
        out.append(front ? g.decode(region, bucket, lane)
                         : *back.entry(group - buckets, lane).record);
      }
      lane = 0;
      if (++group == buckets + back.group_count()) {
        group = 0;
        region = owned.next(region);
      }
    }
    return region >= g.layout.regions;
  }
};

// Exclusive executor for the stripes assigned to this mutable worker.
// After freeze each executor has direct read authority over all stripes.
class Owner {
  Generation* active = nullptr;
  Generation* source = nullptr;
  unsigned region = 0;
  unsigned cold_regions = 0;
  // Only edits and observing a new generation can invalidate a cursor.
  // Advancing the maintenance frontier requires all cursors to be closed.
  Word version = 0;
  unsigned scans = 0;
  bool stalled = false;
  Reader reader;
  Writer writer;
  Stripes stripes;

  void observe() noexcept {
    auto* g = store.observe();
    if (active == g)
      return;
    ++version;
    active = g;
    source = g->source.get();
    if (source)
      cold_regions = 0;
    region = stripes.first;
  }

  // A probe of virgin ctrl can fault once for the zero page and again
  // to make it writable. Cover the initial stripe in short contiguous
  // runs. Growth must commit pages only as old storage is released.
  void prepare_reservation() noexcept {
    auto n = std::min(cold_regions, 4u);
    if (active->prepare_ctrl(stripes.last - cold_regions, n))
      cold_regions -= n;
    else
      cold_regions = 0;
  }

  // Group by authority so the ordinary read loop still overlaps
  // independent requests. Only an opened bucket or possible residual
  // back record can require the second exact lookup.
  void read_moving(Wave w) {
    uint8_t rows[wave_limit], cross[wave_limit];
    unsigned n = 0, last = w.size, extra = 0;
    for (unsigned i = 0; i < w.size; ++i) {
      auto where = source->location(w.codes[i]);
      if (where == Location::source)
        rows[n++] = uint8_t(i);
      else {
        rows[--last] = uint8_t(i);
        if (where == Location::crossing)
          cross[extra++] = uint8_t(i);
      }
    }
    Scratch temp;
    auto gather = [&](Generation& g, unsigned first, unsigned count) {
      if (!count)
        return;
      for (unsigned j = 0; j < count; ++j)
        temp.codes[j] = w.codes[rows[first + j]];
      reader.read(g, temp.view(count));
      for (unsigned j = 0; j < count; ++j)
        w.answer(rows[first + j], {temp.values[j], bool(temp.found[j])});
    };
    gather(*source, 0, n);
    gather(*active, last, w.size - last);
    for (unsigned j = 0; j < extra; ++j) {
      unsigned i = cross[j];
      if (!w.found[i])
        w.answer(i, source->lookup(w.codes[i]));
    }
  }

  static constexpr unsigned idle_groups = 32;
  bool can_maintain() const noexcept { return !store.frozen && !scans; }
  bool advance(unsigned groups) {
    observe();
    bool work = false;
    if (writer.work.first) {
      work = true;
      for (unsigned n = 0; n < 8 && writer.work.step(store.salt); ++n) {}
    }
    if (source) {
      if (!source->retired(region))
        source->move(region, *active, writer.work, groups);
      if (source->retired(region)) {
        region = stripes.next(region);
        if (region >= source->layout.regions) {
          source = nullptr;
          active->release_owner();
        }
      }
      return true;
    }
    if (active && Store::pressure(*active) && store.review(*active)) {
      observe();
      return true;
    }
    return work;
  }

 public:
  Store& store;
  explicit Owner(Store& s, Stripes ranges = {}) : stripes(ranges), store(s) {
    observe();
    // Only a team installed before publication owns a fresh reservation.
    unsigned assigned = stripes.last - stripes.first;
    if (!active && assigned < stripes.period)
      cold_regions = assigned;
  }
  void read(Wave w) noexcept {
    observe();
    if (source)
      read_moving(w);
    else if (active)
      reader.read(*active, w);
    else
      for (unsigned i = 0; i < w.size; ++i)
        w.answer(i, {});
  }
  template <bool report, class Edit>
  void write(Wave w, bool assigned, unsigned& done, Edit edit) {
    if (!active)
      store.start({w.codes, w.size}, assigned ? Words(w.values, w.size) : Words{});
    observe();
    if (cold_regions && w.size >= Layout::lanes) [[unlikely]]
      prepare_reservation();
    ++version;
    if (source) {
      if constexpr (std::is_same_v<Edit, AssignmentEdit> || std::is_same_v<Edit, Erasure>)
        writer.write<report, true>(*active, source, w, done, edit);
      else
        writer.write<report, true>(*active, source, w, done, UserEdit(edit));
    } else
      writer.write<report, false>(*active, nullptr, w, done, edit);
  }
  // Every opened cursor holds off assistance until its terminal
  // fragment. An intervening edit is legal and invalidates the cursor.
  Cursor begin_scan() noexcept {
    observe();
    ++scans;
    return {version};
  }
  Fragment traverse(Cursor& c, Wave& out) noexcept {
    auto limit = std::exchange(out.size, 0u);
    if (c.version == version && active) {
      if (!c.read(c.second ? *source : *active, stripes, out, limit))
        return Fragment::more;
      if (!c.second && source) {
        c = {version};
        c.second = true;
        return Fragment::more;
      }
    }
    --scans;
    return c.version == version ? Fragment::last : Fragment::interrupted;
  }
  bool busy() const noexcept { return source || writer.work.first || stalled; }
  bool needs_retry() const noexcept { return stalled; }
  Overflow::Work& rehashes() noexcept { return writer.work; }

  // An explicit retry reports its own failure. Keep a stalled owner
  // stalled until the retry can actually run and return successfully.
  bool maintain() {
    if (!can_maintain())
      return false;
    bool work = advance(idle_groups);
    stalled = false;
    return work;
  }
  bool assist(unsigned n = 0) noexcept {
    if (stalled || !can_maintain())
      return false;
    // At 26 entries per bucket, 32 groups per wave barely keep up
    // with insertion on the shorter growth interval. Move ahead of
    // demand. Even at 13 bytes per slot 128 buckets fit one release.
    try {
      return advance(n ? (n + 1) / 2 : idle_groups);
    } catch (...) {
      stalled = true;
      return false;
    }
  }
};
}  // namespace ikea::ht::detail
