// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "storage.hpp"

namespace ikea::ht::detail {
// Box columns and private columns present the same view to an executor.
// On return the operand column holds any requested answers. A scan
// fills all three columns from scratch.
struct Wave {
  Word* codes;
  Word* values;
  uint8_t* found;
  unsigned size;
  void answer(unsigned i, Answer a) const {
    values[i] = a.value;
    found[i] = a.found;
  }
  void append(Record r) {
    codes[size] = r.code;
    answer(size++, {r.value, true});
  }
};

template <unsigned capacity>
struct Columns {
  Word codes[capacity], values[capacity];
  uint8_t found[capacity];
  Wave view(unsigned n) { return {codes, values, found, n}; }
};
using Scratch = Columns<wave_limit>;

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

// Issue each column contiguously. Inspection consumes a bucket once
// and reuses its address for the selected slot. Readers also replace
// the quotient with the exact suffix to verify.
struct Probes {
  Ctrl* ctrl[wave_limit];
  byte* address[wave_limit];
  Word quotient[wave_limit];
  void place(unsigned i, Probe p) {
    ctrl[i] = p.ctrl;
    address[i] = p.slots;
    quotient[i] = p.q;
  }
  Probe bucket(unsigned i) const { return {ctrl[i], address[i], quotient[i]}; }
  void issue(const Generation& g, Wave w) {
    for (unsigned i = 0; i < w.size; ++i)
      place(i, g.probe(w.codes[i]));
    for (unsigned i = 0; i < w.size; ++i)
      prefetch(ctrl[i]);
  }
  static void issue_slot(const Packing& fmt, const byte* slot) {
    prefetch(slot);
    prefetch(slot + fmt.key.bytes + 7);
  }
};

class Reader {
  enum class Use { sparse, selective, dense };
  Use predicted = Use::selective;

 public:
  void read(const Generation& g, Wave w) {
    if (w.size < 8) {
      for (unsigned i = 0; i < w.size; ++i)
        w.answer(i, g.lookup(w.codes[i]));
      return;
    }
    Probes probes;
    probes.issue(g, w);
    const auto fmt = g.packing;
    uint8_t active[wave_limit], correction[wave_limit];
    unsigned selected = 0, deferred = 0;
    bool dense = predicted == Use::dense;
    if (!dense) {
      std::fill_n(w.values, w.size, 0);
      std::fill_n(w.found, w.size, 0);
      for (unsigned i = 0; i < w.size; ++i) {
        auto p = probes.bucket(i);
        auto any = p.hits() | unsigned(p.maybe());
        if (predicted == Use::selective) {
          active[selected] = uint8_t(i);
          selected += any != 0;
        } else if (any)
          active[selected++] = uint8_t(i);
      }
    }
    // Both widened loads fit here. A miss can use the same local
    // line every time, without fetching an unrelated packed slot.
    alignas(64) byte blank[16]{};
    auto predict = [&](unsigned i) {
      auto p = probes.bucket(i);
      auto m = p.hits();
      unsigned spill = p.maybe();
      if (dense)
        selected += (m | spill) != 0;
      if ((m & (m - 1)) | spill) [[unlikely]]
        correction[deferred++] = uint8_t(i);
      // Bit 63 cannot occur in a true suffix.
      probes.address[i] = m ? p.slot(std::countr_zero(m), fmt) : blank;
      probes.quotient[i] = p.suffix() | (Word(!m) << 63);
      Probes::issue_slot(fmt, probes.address[i]);
    };
    auto resolve = [&](unsigned i) {
      auto* slot = probes.address[i];
      bool ok = fmt.suffix(slot) == probes.quotient[i];
      auto v = fmt.read(slot);
      w.answer(i, {ok ? v : 0, ok});
    };
    if (dense) {
      for (unsigned i = 0; i < w.size; ++i)
        predict(i);
      for (unsigned i = 0; i < w.size; ++i)
        resolve(i);
    } else {
      for (unsigned j = 0; j < selected; ++j)
        predict(active[j]);
      for (unsigned j = 0; j < selected; ++j)
        resolve(active[j]);
    }
    for (unsigned j = 0; j < deferred; ++j) {
      auto i = correction[j];
      if (!w.found[i])
        w.answer(i, g.lookup(w.codes[i]));
    }
    if (w.size >= 32)
      predicted = selected * 32 <= w.size  ? Use::sparse
                  : selected * 3 >= w.size ? Use::dense
                                           : Use::selective;
  }
};

// Assignment and erasure have one representation for every payload.
// Only the ordinary, settled commit loop needs to inline user edits.
// The shared migration and correction paths borrow the same callable.
struct AssignmentEdit {
  const Word* values;
  Answer operator()(unsigned i, Answer) const noexcept { return {values ? values[i] : 0, true}; }
};
struct Erasure {
  Answer operator()(unsigned, Answer) const noexcept { return {}; }
};
struct UserEdit {
  const void* object;
  Answer (*call)(const void*, unsigned, Answer) noexcept;
  template <class F>
  UserEdit(const F& f)
      : object(&f), call([](const void* ctx, unsigned i, Answer a) noexcept {
          return (*static_cast<const F*>(ctx))(i, a);
        }) {}
  Answer operator()(unsigned i, Answer a) const noexcept { return call(object, i, a); }
};

// Address prediction is separate from ordered commit. No function is
// invoked and no membership is assumed before its place in the stream.
class Writer {
  // Count only completed edits. On either return path, publish once
  // to the caller that owns the wave and any prefix of its replies.
  struct Committed {
    unsigned& done;
    unsigned count = 0;
    ~Committed() { done = count; }
  };

  // Ambiguous locations and unexpected membership use the same exact
  // operation. A modifier runs once, even if publishing its result fails.
  [[gnu::noinline]] Answer exact(Generation::Change& here, Generation::Change* residual, Wave w,
                                 unsigned i, UserEdit edit) {
    auto code = w.codes[i];
    auto& g = here.generation;
    auto p = g.probe(code);
    auto pos = g.locate(p, code, p.hits());
    auto before = g.before(p, pos);
    auto prior = pos;
    Probe old{};
    if (residual && !pos.found()) {
      // An earlier occurrence in this very wave can have promoted
      // the key. Only consult the source if still absent here.
      auto& src = residual->generation;
      old = src.probe(code);
      prior = src.locate(old, code, old.hits());
      before = src.before(old, prior);
    } else
      residual = nullptr;
    auto after = edit(i, before);
    if (after.found)
      g.write(p, code, pos, after.value, work);
    else
      g.erase(p, code, pos);
    here.net += int(after.found) - int(pos.found());
    if (residual && prior.found()) {
      residual->generation.erase(old, code, prior);
      --residual->net;
    }
    return before;
  }

 public:
  Overflow::Work work;
  template <bool report, bool moving, class Edit>
  void write(Generation& active, Generation* source, Wave w, unsigned& done, Edit edit) {
    Generation::Change changes[] = {{active}, {moving ? *source : active}};
    Probes probes;
    Location roles[wave_limit];
    auto from = [&](unsigned i) { return moving && roles[i] == Location::source; };
    if constexpr (moving) {
      for (unsigned i = 0; i < w.size; ++i) {
        roles[i] = source->location(w.codes[i]);
        probes.place(i, changes[from(i)].generation.probe(w.codes[i]));
      }
      for (unsigned i = 0; i < w.size; ++i)
        prefetch(probes.ctrl[i]);
    } else
      probes.issue(active, w);
    const auto fmt = active.packing;
    const bool repack = moving && source->packing != fmt;
    auto format = [&](unsigned i) -> const Packing& {
      return repack && from(i) ? source->packing : fmt;
    };
    // A match is the best address to warm. Otherwise choose a
    // vacancy. If neither exists, lane zero is safe to speculate on.
    uint8_t predicted[wave_limit];
    for (unsigned i = 0; i < w.size; ++i) {
      auto p = probes.bucket(i);
      auto match = p.hits();
      auto vacant = p.ctrl->vacant();
      auto lane = std::countr_zero(match ? match : vacant) & 31;
      predicted[i] = uint8_t(lane);
      auto& layout = format(i);
      auto* slot = p.slot(lane, layout);
      probes.address[i] = slot;
      prefetch_write(slot);
      prefetch_write(slot + layout.stride);
    }

    Committed prefix{done};
    for (auto& i = prefix.count; i < w.size; ++i) {
      auto lane = predicted[i];
      auto& fmt = format(i);
      auto& here = changes[from(i)];
      auto& g = here.generation;
      auto& ctrl = *probes.ctrl[i];
      auto* slot = probes.address[i];
      auto q = probes.quotient[i];
      auto suffix = q >> Layout::fp_bits;
      Answer before;
      if (moving && roles[i] == Location::crossing) [[unlikely]]
        before = exact(here, &changes[1], w, i, edit);
      else if (unsigned(ctrl.matches(lane, q)) & (fmt.suffix(slot) == suffix)) {
        before = {fmt.read(slot), true};
        auto after = edit(i, before);
        if (after.found && fmt.value.fits(after.value)) [[likely]]
          fmt.update(slot, after.value);
        else if (after.found)
          g.write(g.probe(w.codes[i]), w.codes[i], {lane}, after.value, work);
        else {
          ctrl.erase(lane);
          --here.net;
        }
      } else if (!(ctrl.matches(q) | unsigned(ctrl.maybe(q)))) {
        // Absence is established now. A preceding edit may still have
        // claimed the selected lane, even for an unrelated key.
        auto after = edit(i, {});
        if (after.found) {
          if (unsigned(!ctrl.occupied(lane)) & fmt.key.fits(suffix) & fmt.value.fits(after.value))
              [[likely]] {
            fmt.write(slot, suffix, after.value);
            ctrl.publish(lane, q);
          } else
            g.write(g.probe(w.codes[i]), w.codes[i], {}, after.value, work);
          ++here.net;
        }
      } else {
        before = exact(here, nullptr, w, i, edit);
      }
      if constexpr (report)
        w.answer(i, before);
    }
  }
};
}  // namespace ikea::ht::detail
