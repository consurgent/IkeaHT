// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <type_traits>
#include <utility>

#include "../types.hpp"
#include "control.hpp"
#include "execute.hpp"
#include "generation.hpp"
#include "layout.hpp"
#include "overflow.hpp"
#include "store.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
enum class Fragment : uint8_t { more, last, interrupted, stop };

// Indices survive a yield. The owner checks the version before
// resuming. Limit both rows and empty ctrl inspected per turn.
struct Cursor {
  Word version = 0;
  unsigned region = 0;
  size_t group = 0;
  unsigned lane = 0;
  bool second = false, whole = false;
  bool read(const Generation& g, Stripes owned, Wave& out, unsigned limit) {
    if (owned.first == owned.last)
      return true;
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
      unsigned count = std::popcount(mask);
      unsigned take = std::min(count, limit - out.size);
      auto used = take < count ? first_lanes(mask, take) : mask;
      if (used && front) {
        g.decoder(region, bucket).unpack(used, out.codes + out.size, out.values + out.size);
        out.size += take;
      } else {
        for (auto bits = used; bits; bits &= bits - 1) {
          auto row = back.entry(group - buckets, std::countr_zero(bits));
          out.codes[out.size] = row->code;
          out.values[out.size++] = row->value;
        }
      }
      if (used != mask) {
        lane = std::countr_zero(mask ^ used);
        return false;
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
  // runs. During growth, each source commits its children as it starts.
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
    bool work = rehashes.step(store.salt, 8);
    if (source) {
      if (!source->retired(region))
        source->move(region, *active, rehashes, int(groups * Layout::target));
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
  Overflow::Work rehashes;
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
  void write(Wave w, bool assigned, Failures& failures, Edit edit) {
    if (!active)
      store.start({w.codes, w.size}, assigned ? Words(w.values, w.size) : Words{});
    observe();
    if (cold_regions && w.size >= Layout::lanes) [[unlikely]]
      prepare_reservation();
    ++version;
    if (source) {
      if constexpr (std::is_same_v<Edit, AssignmentEdit> || std::is_same_v<Edit, Erasure>)
        edit_wave<report, true>(rehashes, *active, source, w, failures, edit);
      else
        edit_wave<report, true>(rehashes, *active, source, w, failures, UserEdit(edit));
    } else
      edit_wave<report, false>(rehashes, *active, nullptr, w, failures, edit);
  }
  // Only Fragment::more leaves a live cursor. The next turn either
  // resumes it in traverse or releases it in end_scan on a stop.
  // Edits can invalidate it. Assistance waits for every release.
  Cursor begin_scan(scan_scope scope = scan_scope::all) noexcept {
    observe();
    ++scans;
    return {.version = version, .whole = store.frozen && scope == scan_scope::all};
  }
  void end_scan() noexcept {
    assert(scans);
    --scans;
  }
  Fragment traverse(Cursor& c, Wave& out) noexcept {
    auto limit = std::exchange(out.size, 0u);
    if (c.version == version && active) {
      bool complete =
          c.read(c.second ? *source : *active, c.whole ? Stripes{} : stripes, out, limit);
      if constexpr (Wave::scan_keys) {
        const auto mix = store.mix;
        auto* codes = out.codes;
        for (unsigned i = 0; i < out.size; ++i)
          codes[i] = mix.key(codes[i]);
      }
      if (!complete)
        return Fragment::more;
      if (!c.second && source) {
        c = {version};
        c.second = true;
        return Fragment::more;
      }
    }
    end_scan();
    return c.version == version ? Fragment::last : Fragment::interrupted;
  }
  bool busy() const noexcept { return source || rehashes.pending() || stalled; }
  bool needs_retry() const noexcept { return stalled; }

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
    // demand, by the records in up to 128 full buckets.
    try {
      return advance(n ? (n + 1) / 2 : idle_groups);
    } catch (...) {
      stalled = true;
      return false;
    }
  }
};
}  // namespace ikea::ht::detail
