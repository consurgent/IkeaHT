// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstring>
#include <type_traits>

#if defined(_MSC_VER) && defined(_M_X64)
#include <immintrin.h>
#endif

#include "control.hpp"
#include "generation.hpp"
#include "layout.hpp"
#include "overflow.hpp"
#include "packing.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// Zen 4 benefits from an L2 hint for both ctrl and read
// slots. Only a compiler target identifying that core opts in.
inline void prefetch_read(const void* p) {
#if defined(__tune_znver4__)
  __builtin_prefetch(p, 0, 2);
#elif defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p);
#elif defined(_MSC_VER) && defined(_M_X64)
  _mm_prefetch(static_cast<const char*>(p), _MM_HINT_T0);
#else
  (void)p;
#endif
}
inline void prefetch_write(const void* p) {
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p, 1);
#else
  prefetch_read(p);
#endif
}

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
  void issue_ctrl(unsigned n) const {
    // Both readers and writers issue ctrl for a whole wave before inspection.
    // On server Arm only this stage benefits consistently from L2.
    for (unsigned i = 0; i < n; ++i) {
#if defined(__aarch64__) && !defined(__APPLE__) && (defined(__GNUC__) || defined(__clang__))
      __builtin_prefetch(ctrl[i], 0, 2);
#else
      prefetch_read(ctrl[i]);
#endif
    }
  }
  // Share one placement loop across callers. In large edit kernels
  // inlining this loop can turn probe() into a call per key, returning
  // a three-word aggregate on the stack.
  [[gnu::noinline]] void issue(const Generation& g, Wave w) {
    for (unsigned i = 0; i < w.size; ++i)
      place(i, g.probe(w.codes[i]));
    issue_ctrl(w.size);
  }
  static void issue_slot(const Packing& fmt, const byte* slot) {
    prefetch_read(slot);
    prefetch_read(slot + fmt.key.bytes + 7);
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
      IKEAHT_IF_UNLIKELY ((m & (m - 1)) | spill)
        correction[deferred++] = uint8_t(i);
      // Bit 63 cannot occur in a true suffix. A miss reads the blank
      // slot and must fail verification even for an empty suffix.
#if !defined(__clang__) && (defined(__GNUC__) || defined(_M_X64))
      // GCC and x64 MSVC can branch on each mask, even to choose between
      // two addresses, so blend them instead. countr_zero(0u) is 32. Its
      // high bit marks a miss and its low bits are a safe offset.
#if defined(_MSC_VER) && !IKEAHT_CXX20 && !defined(__AVX2__)
      // The C++17 bit scan checks for zero. Give just this lookup a
      // sentinel so a miss produces 32 without an unpredictable branch.
      const unsigned lane = countr_zero((Word{1} << Layout::lanes) | m);
#else
      const unsigned lane = countr_zero(m);
#endif
      const Word miss = lane / Layout::lanes;
      auto slots = reinterpret_cast<uintptr_t>(p.slots);
      slots ^= (slots ^ reinterpret_cast<uintptr_t>(blank)) & (uintptr_t{0} - uintptr_t(miss));
      probes.address[i] = reinterpret_cast<byte*>(slots) + (lane % Layout::lanes) * fmt.stride;
      probes.quotient[i] = p.suffix() | (miss << 63);
#else
      probes.address[i] = m ? p.slot(countr_zero(m), fmt) : blank;
      probes.quotient[i] = p.suffix() | (Word(!m) << 63);
#endif
      Probes::issue_slot(fmt, probes.address[i]);
    };
    auto resolve = [&](unsigned i) {
      auto* slot = probes.address[i];
      bool ok = fmt.suffix(slot) == probes.quotient[i];
      auto v = fmt.read(slot);
      w.answer(i, {v & (Word{0} - Word(ok)), ok});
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

// Edits outside their predicted slot. A back yard may have to grow, and
// that is the only commit that can fail. It costs one request, which
// leaves its key as it was. The rest of the wave still commits.
struct Exact {
  Overflow::Work& work;
  Failures& failures;
  Wave w;

  [[gnu::noinline]] bool write(Generation& g, const Probe& p, unsigned i, const Position& pos,
                               Word value) const noexcept {
    try {
      g.write(p, w.codes[i], pos, value, work);
      return true;
    } catch (...) {
      failures.add(w, i);
      return false;
    }
  }

  // Ambiguous locations and unexpected membership use the same
  // operation. A modifier runs once, even if publishing its result
  // fails. Answer first, so that a failure can replace the answer.
  [[gnu::noinline]] void apply(Generation::Change& here, Generation::Change* residual, unsigned i,
                               UserEdit edit) const noexcept {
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
    w.answer(i, before);
    if (!after.found)
      here.erase(p, code, pos);
    else if (pos.back)
      return g.amend(*pos.back.record, after.value);
    else if (!write(g, p, i, pos, after.value))
      return;
    here.net += int(after.found) - int(pos.found());
    if (residual && prior.found()) {
      residual->generation.erase(old, code, prior);
      --residual->net;
    }
  }
};

// Predict locations for the entire wave. Each edit must still observe
// the exact state left by earlier commits. Both ordinary execution and
// migration enqueue any unfinished back-yard work on the same owner.
template <bool report, bool moving, class Edit>
void edit_wave(Overflow::Work& work, Generation& active, Generation* source, Wave w,
               Failures& failures, Edit edit) noexcept {
  Generation::Change changes[] = {{active}, {moving ? *source : active}};
  const Exact exact{work, failures, w};
  Probes probes;
  Location roles[wave_limit];
  auto from = [&](unsigned i) { return moving && roles[i] == Location::source; };
  if constexpr (moving) {
    for (unsigned i = 0; i < w.size; ++i) {
      roles[i] = source->location(w.codes[i]);
      probes.place(i, changes[from(i)].generation.probe(w.codes[i]));
    }
    probes.issue_ctrl(w.size);
  } else
    probes.issue(active, w);
  const auto fmt = active.packing;
  const bool repack = moving && source->packing != fmt;
  auto format = [&](unsigned i) -> const Packing& {
    return repack && from(i) ? source->packing : fmt;
  };
  // A lane from 32 up predicts absence. Its low bits still name the
  // slot to fill. Clear the last word, which can be read past the wave.
  uint8_t predicted[wave_limit + 8];
  std::memset(predicted + w.size / 8 * 8, 0, 8);
  auto issue = [&](unsigned i, Probe p, unsigned lane) {
    predicted[i] = uint8_t(lane);
    auto& layout = format(i);
    auto* slot = p.slot(lane % Layout::lanes, layout);
    probes.address[i] = slot;
    prefetch_write(slot);
    prefetch_write(slot + layout.stride);
  };
  // Until the first missing fingerprint there is no need to select
  // a vacancy. During migration some keys need both generations.
  unsigned leading = 0;
  if constexpr (!moving) {
    for (; leading < w.size; ++leading) {
      auto p = probes.bucket(leading);
      auto hits = p.hits();
      if (!hits)
        break;
      issue(leading, p, countr_zero(hits));
    }
  }
  for (unsigned i = leading; i < w.size; ++i) {
    auto p = probes.bucket(i);
    auto lane = p.ctrl->preferred(p.q);
    issue(i, p, moving && roles[i] == Location::crossing ? lane | Layout::lanes : lane);
  }

  auto replace = [&](unsigned i, const Packing& layout) {
    auto* slot = probes.address[i];
    Answer before{layout.read(slot), true};
    auto after = edit(i, before);
    if constexpr (report)
      w.answer(i, before);
    bool in_place = after.found && layout.value.fits(after.value);
    IKEAHT_IF_LIKELY (in_place)
      layout.update(slot, after.value);
    else {
      auto& here = changes[from(i)];
      unsigned lane = predicted[i];
      if (after.found)
        exact.write(here.generation, here.generation.probe(w.codes[i]), i, {lane}, after.value);
      else {
        probes.ctrl[i]->erase(lane);
        --here.net;
      }
    }
    return in_place;
  };

  // Test ctrl first. Reading a vacant slot on a fresh page can fault
  // in the shared zero page just before the first write faults again.
  auto matches = [&](unsigned i, const Packing& layout) {
    auto q = probes.quotient[i];
    return probes.ctrl[i]->matches(predicted[i], q) &&
           layout.suffix(probes.address[i]) == q >> Layout::fp_bits;
  };
  // Commit the leading run in order. In-place edits preserve every
  // predicted fingerprint, including aliases, so only an erasure has to
  // test ctrl again. Any other removal ends the run.
  constexpr bool erasing = std::is_same_v<Edit, Erasure>;
  unsigned first = 0;
  while (first < leading &&
         (erasing ? matches(first, fmt)
                  : fmt.suffix(probes.address[first]) == probes.quotient[first] >> Layout::fp_bits))
    if (!replace(first++, fmt) && !erasing)
      break;

  // Commit predicted absences first, then the other rows. Each loop
  // repeats one outcome however randomly the wave mixes them. Equal
  // keys share a prediction, so they stay in order.
  Word absent[wave_limit / 64]{};
  for (unsigned i = first / 8 * 8; i < w.size; i += 8) {
    // Carry lanes from 32 up into the top bit of each byte, then
    // gather the eight bits.
    Word x;
    std::memcpy(&x, predicted + i, sizeof(x));
    x = (x + 0x6060606060606060) & 0x8080808080808080;
    absent[i / 64] |= (x * 0x0002040810204081 >> 56) << (i % 64);
  }
  for (bool missing : {true, false})
    for (unsigned base = first / 64 * 64; base < w.size; base += 64) {
      Word m =
          (missing ? absent[base / 64] : ~absent[base / 64]) & ones(std::min(64u, w.size - base));
      if (base < first)
        m &= ~ones(first - base);
      for (; m; m &= m - 1) {
        const unsigned i = base + first_bit(m), lane = predicted[i] % Layout::lanes;
        auto& here = changes[from(i)];
        auto& layout = format(i);
        const bool crossing = moving && roles[i] == Location::crossing;
        if (missing) {
          auto& ctrl = *probes.ctrl[i];
          auto q = probes.quotient[i];
          IKEAHT_IF_LIKELY (!(unsigned(crossing) | ctrl.matches(q) | unsigned(ctrl.maybe(q)))) {
            // Absence is established now. A preceding edit may still have
            // claimed the selected lane, even for an unrelated key.
            auto after = edit(i, {});
            if constexpr (report)
              w.answer(i, {});
            if (!after.found)
              continue;
            auto suffix = q >> Layout::fp_bits;
            IKEAHT_IF_LIKELY (unsigned(!ctrl.occupied(lane)) & layout.key.fits(suffix) &
                              layout.value.fits(after.value)) {
              layout.write(probes.address[i], suffix, after.value);
              ctrl.publish(lane, q);
              ++here.net;
            } else {
              auto& g = here.generation;
              here.net += exact.write(g, g.probe(w.codes[i]), i, {}, after.value);
            }
            continue;
          }
          // Sorted input repeats a new key within the wave. Its first
          // row has just filled this slot.
          predicted[i] = uint8_t(lane);
        }
        IKEAHT_IF_LIKELY (matches(i, layout))
          replace(i, layout);
        else
          exact.apply(here, crossing ? &changes[1] : nullptr, i, edit);
      }
    }
  // A moving range can still have released pages or a second
  // authority. Never relocate keys while predictions remain live.
  if constexpr (!moving && !std::is_same_v<Edit, AssignmentEdit>)
    if (changes[0].revisit != ~0u)
      active.refresh(changes[0].revisit);
}
}  // namespace ikea::ht::detail
