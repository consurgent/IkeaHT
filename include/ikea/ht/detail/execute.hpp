// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "storage.hpp"

namespace ikea::ht::detail {
// Box columns and private columns present the same view to an executor.
// On return the operand column holds any requested answers.
struct Wave {
  const Word* codes;
  Word* values;
  uint8_t* found;
  unsigned size;
  void answer(unsigned i, Answer a) const {
    values[i] = a.value;
    found[i] = a.found;
  }
};

template <unsigned capacity>
struct Columns {
  Word codes[capacity], values[capacity];
  uint8_t found[capacity];
  Wave view(unsigned n) { return {codes, values, found, n}; }
  void row(unsigned i, Record r) {
    codes[i] = r.code;
    values[i] = r.value;
    found[i] = true;
  }
};
using Scratch = Columns<wave_limit>;

// Indices survive a yield. A caller has to check the owner's version
// before resuming. Limit both rows and empty ctrl inspected per turn.
struct Cursor {
  unsigned region = 0;
  size_t group = 0;
  unsigned lane = 0;
  bool second = false;
  bool read(const Generation& g, Stripes owned, auto& out, unsigned& count, unsigned limit) {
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
        if (count == limit)
          return false;
        out.row(count++,
                front ? g.decode(region, bucket, lane) : *back.entry(group - buckets, lane).record);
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

struct Probes {
  Probe rows[wave_limit];
  void issue(const Generation& g, Wave w) {
    for (unsigned i = 0; i < w.size; ++i)
      rows[i] = g.probe(w.codes[i]);
    for (unsigned i = 0; i < w.size; ++i)
      prefetch(rows[i].ctrl);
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
        const auto& p = probes.rows[i];
        auto any = p.hits() | unsigned(p.maybe());
        if (predicted == Use::selective) {
          active[selected] = uint8_t(i);
          selected += any != 0;
        } else if (any)
          active[selected++] = uint8_t(i);
      }
    }
    auto predict = [&](unsigned i) {
      auto& p = probes.rows[i];
      auto m = p.hits();
      unsigned spill = p.maybe();
      if (dense)
        selected += (m | spill) != 0;
      if ((m & (m - 1)) | spill) [[unlikely]]
        correction[deferred++] = uint8_t(i);
      // A missed prediction selects a safe dummy lane. Bit 63
      // cannot occur in a true suffix.
      p.slots = p.slot(std::countr_zero(m) & 31, fmt);
      p.q = p.suffix() | (Word(!m) << 63);
      Probes::issue_slot(fmt, p.slots);
    };
    auto resolve = [&](unsigned i) {
      const auto& p = probes.rows[i];
      bool ok = fmt.suffix(p.slots) == p.q;
      auto v = fmt.read(p.slots);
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
  bool expect_hits = false;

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
        probes.rows[i] = changes[from(i)].generation.probe(w.codes[i]);
      }
      for (unsigned i = 0; i < w.size; ++i)
        prefetch(probes.rows[i].ctrl);
    } else
      probes.issue(active, w);
    const auto fmt = active.packing;
    const bool repack = moving && source->packing != fmt;
    auto format = [&](unsigned i) -> const Packing& {
      return repack && from(i) ? source->packing : fmt;
    };
    const bool replacing = expect_hits;
    uint8_t predicted[wave_limit];
    // Warm the address that will most often be written. A prediction
    // of absence is never sufficient evidence to insert.
    for (unsigned i = 0; i < w.size; ++i) {
      auto p = probes.rows[i];
      auto m = replacing ? p.hits() : p.ctrl->vacant();
      auto lane = std::countr_zero(m) & 31;
      predicted[i] = uint8_t(lane);
      auto& layout = format(i);
      auto* slot = p.slot(lane, layout);
      prefetch_write(slot);
      prefetch_write(slot + layout.stride);
    }
    unsigned present = 0;
    for (unsigned i = 0; i < w.size; ++i) {
      auto p = probes.rows[i];
      auto lane = predicted[i];
      auto& fmt = format(i);
      auto& here = changes[from(i)];
      auto& count = here.net;
      auto& g = here.generation;
      auto* slot = p.slot(lane, fmt);
      done = i;
      Answer before;
      if (moving && roles[i] == Location::crossing) [[unlikely]]
        before = exact(here, &changes[1], w, i, edit);
      else if (replacing &&
               (unsigned(p.ctrl->matches(lane, p.q)) & (fmt.suffix(slot) == p.suffix()))) {
        before = {fmt.read(slot), true};
        auto after = edit(i, before);
        if (after.found && fmt.value.fits(after.value)) [[likely]]
          fmt.update(slot, after.value);
        else if (after.found)
          g.write(p, w.codes[i], {lane}, after.value, work);
        else {
          p.ctrl->erase(lane);
          --count;
        }
      } else if (!(p.hits() | unsigned(p.maybe()))) {
        auto after = edit(i, {});
        if (after.found) {
          auto free = p.ctrl->vacant();
          if (unsigned(free != 0) & fmt.key.fits(p.suffix()) & fmt.value.fits(after.value))
              [[likely]] {
            auto j = std::countr_zero(free);
            fmt.write(p.slot(j, fmt), p.suffix(), after.value);
            p.ctrl->publish(j, p.q);
          } else
            g.write(p, w.codes[i], {}, after.value, work);
          ++count;
        }
      } else {
        before = exact(here, nullptr, w, i, edit);
      }
      present += before.found;
      if constexpr (report)
        w.answer(i, before);
    }
    done = w.size;
    if (w.size >= 32)
      expect_hits = present * 4 >= w.size;
  }
};
}  // namespace ikea::ht::detail
