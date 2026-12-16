// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "store.hpp"

namespace ikea::ht::detail {
// Exclusive executor for the stripes assigned to this mutable worker.
// After freeze each executor has direct read authority over all stripes.
class Owner {
  Generation* active = nullptr;
  Generation* source = nullptr;
  unsigned region = 0;
  unsigned cold_regions = 0;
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

 public:
  Store& store;
  Word version = 0;
  std::exception_ptr maintenance_error;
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
      store.start(w, assigned);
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
  bool traverse(Cursor& c, auto& out, unsigned& rows, unsigned limit) const {
    if (!active)
      return true;
    if (!c.second) {
      if (!c.read(*active, stripes, out, rows, limit))
        return false;
      if (!source)
        return true;
      c = {};
      c.second = true;
      return false;
    }
    return c.read(*source, stripes, out, rows, limit);
  }
  Word begin_scan() noexcept {
    observe();
    return version;
  }
  bool busy() const noexcept { return source || writer.work.first || maintenance_error; }
  Overflow::Work& rehashes() noexcept { return writer.work; }
  bool step(unsigned groups = 32) {
    if (store.frozen)
      return false;
    observe();
    bool work = false;
    if (writer.work.first) {
      ++version;
      work = true;
      for (unsigned n = 0; n < 8 && writer.work.step(store.salt); ++n) {}
    }
    if (source) {
      ++version;
      if (!source->retired(region))
        source->move(region, *active, writer.work, groups);
      if (source->retired(region)) {
        region = stripes.next(region);
        if (region >= source->layout.regions) {
          source = nullptr;
          store.release(*active);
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
  void assist(unsigned n) noexcept {
    if (maintenance_error || store.frozen)
      return;
    // At 26 entries per bucket, 32 groups per wave barely keep up
    // with insertion on the shorter growth interval. Move ahead of
    // demand. Even at 13 bytes per slot 128 buckets fit one release.
    try {
      step((n + 1) / 2);
    } catch (...) {
      maintenance_error = std::current_exception();
    }
  }
};
}  // namespace ikea::ht::detail
