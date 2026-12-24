// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstring>
#if defined(__AVX512BW__) && defined(__AVX512VL__)
#include <immintrin.h>
#endif

#include "layout.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
struct Range {
  Word lo = ~Word{}, hi = 0;
  void add(Range r) {
    lo = std::min(lo, r.lo);
    hi = std::max(hi, r.hi);
  }
};

struct Field {
  Word base, mask;
  unsigned bytes;
#if IKEAHT_CXX20
  bool operator==(const Field&) const = default;
#else
  constexpr bool operator==(const Field& other) const noexcept {
    return base == other.base && mask == other.mask && bytes == other.bytes;
  }
  constexpr bool operator!=(const Field& other) const noexcept { return !(*this == other); }
#endif
  bool fits(Word x) const { return x - base <= mask; }
  static Field pack(Range r, unsigned minimum = 0) {
    if (r.hi < r.lo)
      r = {0, 0};
    unsigned bytes = std::max(minimum, unsigned(bit_width(r.hi - r.lo) + 7) / 8);
    Word mask = ones(bytes * 8);
    if ((r.hi ^ r.lo) <= mask)
      return {r.lo & ~mask, mask, bytes};
    auto slack = (mask - (r.hi - r.lo)) / 2;
    return {std::min(r.lo - std::min(r.lo, slack), ~mask), mask, bytes};
  }
};

struct Packing {
  Field key, value;
  unsigned stride;
#if IKEAHT_CXX20
  bool operator==(const Packing&) const = default;
#else
  constexpr bool operator==(const Packing& other) const noexcept {
    return key == other.key && value == other.value && stride == other.stride;
  }
  constexpr bool operator!=(const Packing& other) const noexcept { return !(*this == other); }
#endif
  Packing(Field k, Field v) : key(k), value(v), stride(k.bytes + v.bytes) {}
  static Word load(const byte* p) {
    Word w;
    std::memcpy(&w, p, sizeof(w));
    return w;
  }
  Word suffix(const byte* slot) const { return (load(slot) & key.mask) + key.base; }
  Word read(const byte* slot) const { return (load(slot + key.bytes) & value.mask) + value.base; }
  // Store exactly n little-endian bytes. The two stores may overlap
  // inside the same field. Nothing beyond its end is overwritten.
  static void store(byte* p, Word x, unsigned n) {
#if defined(__AVX512BW__) && defined(__AVX512VL__)
    _mm_mask_storeu_epi8(p, (1u << n) - 1, _mm_cvtsi64_si128(x));
#else
    if (n >= 4) {
      auto last = x >> ((n - 4) * 8);
      std::memcpy(p, &x, 4);
      std::memcpy(p + n - 4, &last, 4);
    } else if (n >= 2) {
      auto last = x >> ((n - 2) * 8);
      std::memcpy(p, &x, 2);
      std::memcpy(p + n - 2, &last, 2);
    } else if (n)
      *p = byte(x);
#endif
  }
  void update(byte* slot, Word v) const { store(slot + key.bytes, v - value.base, value.bytes); }
  // Only the bytes of this slot may be written. Two overlapping words
  // cover wide records. The common bytes have the same value in both.
  void write(byte* slot, Word suffix, Word v) const {
    Word k = suffix - key.base;
    v -= value.base;
    Word first = k | (v << (8 * key.bytes));
    if (stride >= 8) {
      auto offset = stride - 8;
      Word last = (k >> (8 * offset)) | (v << (8 * (8 - value.bytes)));
      std::memcpy(slot, &first, 8);
      std::memcpy(slot + offset, &last, 8);
    } else {
      store(slot, first, stride);
    }
  }
};

// Only the initial field choice depends on the sample. Every subsequent
// request must be representable, including the excluded extremes.
[[gnu::noinline]] inline Range sample(Words x) {
  Range outer, inner;
  for (auto v : x) {
    inner.lo = std::min(inner.lo, std::max(v, outer.lo));
    inner.hi = std::max(inner.hi, std::min(v, outer.hi));
    outer.add({v, v});
  }
  return x.size() >= 64 ? inner : outer;
}
// Row numbers and timestamps outgrow the range of their first wave. When
// its first and last quarters do not overlap, assume that the same slope
// holds for the given number of rows. A shuffled column has no trend.
[[gnu::noinline]] inline Range trend(Words x, Word rows) {
  const size_t n = x.size() / 4;
  if (n < 16)
    return {};
  auto first = sample(x.first(n)), last = sample(x.last(n));
  // At least half a wave separates the two samples.
  const Word steps = rows / (2 * n) + 1;
  auto reach = [&](Word gap, Word room) { return gap > room / steps ? room : gap * steps; };
  if (first.hi < last.lo)
    return {first.lo, last.lo + reach(last.lo - first.hi, ~last.lo)};
  if (last.hi < first.lo)
    return {last.hi - reach(first.lo - last.hi, last.hi), first.hi};
  return {};
}
// Each of several workers sees its own share of the rows.
inline Packing estimate(Layout layout, const Permutation& mix, unsigned workers, Words codes,
                        Words values, bool map) {
  const Word rows = Word(layout.groups()) * Layout::target / workers;
  auto k = sample(codes), v = sample(values);
  v.add(trend(values, rows));
  Word keys[wave_limit];
  for (size_t i = 0; i < codes.size(); ++i)
    keys[i] = mix.key(codes[i]);
  // Mixing scatters a trend but preserves the highest bit that varies.
  if (auto t = trend({keys, codes.size()}, rows); t.lo < t.hi) {
    const Word varying = ones(unsigned(bit_width(t.lo ^ t.hi)));
    k.add({codes[0] & ~varying, codes[0] | varying});
  }
  auto shift = layout.shift + Layout::fp_bits;
  Field suffix = Field::pack({k.lo >> shift, k.hi >> shift});
  return {suffix, Field::pack(v, map ? 1 : 0)};
}
}  // namespace ikea::ht::detail
