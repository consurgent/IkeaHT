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

struct Scratch {
  Word codes[wave_limit], values[wave_limit];
  uint8_t found[wave_limit];
  Wave view(unsigned n) { return {codes, values, found, n}; }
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
    if (predicted == Use::sparse) {
      for (unsigned i = 0; i < w.size; ++i) {
        auto p = probes.rows[i];
        auto m = p.hits();
        if (m || p.maybe()) {
          ++selected;
          w.answer(i, g.before(p, g.locate(p, w.codes[i], m)));
        } else
          w.answer(i, {});
      }
    } else {
      bool dense = predicted == Use::dense;
      for (unsigned i = 0; i < w.size; ++i) {
        auto& p = probes.rows[i];
        unsigned m = p.hits();
        bool possible = p.maybe();
        active[selected] = uint8_t(i);
        selected += (m != 0) | possible;
        if (!dense && !m && !possible) {
          w.answer(i, {});
          continue;
        }
        // An empty mask selects a safe dummy lane. Bit 63 is
        // unreachable in a real suffix and prevents a false hit.
        p.slots = p.slot(std::countr_zero(m) & 31, fmt);
        p.q = p.suffix() | (Word(!m) << 63);
        Probes::issue_slot(fmt, p.slots);
        correction[deferred] = uint8_t(i);
        deferred += ((m & (m - 1)) != 0) | possible;
      }
      auto resolve = [&](unsigned i) {
        const auto& p = probes.rows[i];
        bool ok = fmt.suffix(p.slots) == p.q;
        auto v = fmt.read(p.slots);
        w.answer(i, {ok ? v : 0, ok});
      };
      if (dense)
        for (unsigned i = 0; i < w.size; ++i)
          resolve(i);
      else
        for (unsigned j = 0; j < selected; ++j)
          resolve(active[j]);
      for (unsigned j = 0; j < deferred; ++j) {
        auto i = correction[j];
        if (!w.found[i])
          w.answer(i, g.lookup(w.codes[i]));
      }
    }
    if (w.size >= 32)
      predicted = selected * 16 <= w.size  ? Use::sparse
                  : selected * 2 >= w.size ? Use::dense
                                           : Use::selective;
  }
};

// Address prediction is separate from ordered commit. No function is
// invoked and no membership is assumed before its place in the stream.
class Writer {
  bool stage = false;

 public:
  template <bool report, class Edit>
  void write(Generation& g, Wave w, size_t& count, unsigned& done, Edit edit) {
    Probes probes;
    probes.issue(g, w);
    if (stage) {
      for (unsigned i = 0; i < w.size; ++i) {
        auto p = probes.rows[i];
        auto m = p.hits();
        if (m)
          Probes::issue_slot(g.packing, p.slot(std::countr_zero(m), g.packing));
      }
    }
    unsigned present = 0;
    for (; done < w.size; ++done) {
      auto i = done;
      auto p = probes.rows[i];
      auto code = w.codes[i];
      auto pos = g.locate(p, code, p.hits());
      auto before = g.before(p, pos);
      auto after = edit(i, before);
      if (after.found)
        g.write(p, code, pos, after.value);
      else
        g.erase(p, code, pos);
      present += pos.found();
      count += int(after.found) - int(pos.found());
      if constexpr (report)
        w.answer(i, before);
    }
    if (w.size >= 32)
      stage = present * 4 >= w.size;
  }
};
}  // namespace ikea::ht::detail
