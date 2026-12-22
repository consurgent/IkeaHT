// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>

#include "layout.hpp"
#include "word.hpp"
// MSVC x64 provides SSE2 without defining __SSE2__.
#if defined(__SSE2__) || defined(_M_X64) || defined(__AVX2__) || defined(__AVX512BW__)
#include <immintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

namespace ikea::ht::detail {
struct alignas(64) Ctrl {
  static constexpr uint16_t live = 1u << Layout::fp_bits, summary = 1u << 15;
  uint16_t lanes[Layout::lanes];

  unsigned equal(uint16_t mask, uint16_t value) const {
#if defined(__AVX512BW__)
    auto x = _mm512_load_si512(lanes);
    return _mm512_cmpeq_epi16_mask(_mm512_and_si512(x, _mm512_set1_epi16(mask)),
                                   _mm512_set1_epi16(value));
#elif defined(__AVX2__)
    auto part = [&](unsigned i) {
      auto x = _mm256_load_si256(reinterpret_cast<const __m256i*>(lanes + i));
      return _mm256_cmpeq_epi16(_mm256_and_si256(x, _mm256_set1_epi16(mask)),
                                _mm256_set1_epi16(value));
    };
    auto halves = _mm256_packs_epi16(part(0), part(16));
    return unsigned(_mm256_movemask_epi8(_mm256_permute4x64_epi64(halves, 0xd8)));
#elif defined(__SSE2__) || defined(_M_X64)
    auto part = [&](unsigned i) {
      auto x = _mm_load_si128(reinterpret_cast<const __m128i*>(lanes + i));
      return _mm_cmpeq_epi16(_mm_and_si128(x, _mm_set1_epi16(mask)), _mm_set1_epi16(value));
    };
    // True lanes are -1. Signed narrowing preserves their sign bits.
    auto half = [&](unsigned i) {
      return unsigned(_mm_movemask_epi8(_mm_packs_epi16(part(i), part(i + 8))));
    };
    return half(0) | (half(16) << 16);
#elif defined(__ARM_NEON)
    // Both bytes of a comparison carry the same answer. Take one per
    // lane, then give each of eight neighbors a distinct bit. Three
    // pairwise sums assemble four consecutive bytes without carries.
    auto compare = [&](unsigned i) {
      auto x = vandq_u16(vld1q_u16(lanes + i), vdupq_n_u16(mask));
      return vreinterpretq_u8_u16(vceqq_u16(x, vdupq_n_u16(value)));
    };
    auto half = [&](unsigned i) {
      auto bits = vcreate_u8(0x8040201008040201ull);
      auto bytes = vuzpq_u8(compare(i), compare(i + 8)).val[0];
      return vandq_u8(bytes, vcombine_u8(bits, bits));
    };
#if defined(__aarch64__)
    auto pairs = vpaddq_u8(half(0), half(16));
    auto fours = vpaddq_u8(pairs, pairs);
    return vgetq_lane_u32(vreinterpretq_u32_u8(vpaddq_u8(fours, fours)), 0);
#else
    auto pairs = [](uint8x16_t x) { return vpadd_u8(vget_low_u8(x), vget_high_u8(x)); };
    auto fours = vpadd_u8(pairs(half(0)), pairs(half(16)));
    return vget_lane_u32(vreinterpret_u32_u8(vpadd_u8(fours, fours)), 0);
#endif
#elif defined(__wasm_simd128__)
    auto part = [&](unsigned i) {
      auto x = wasm_v128_and(wasm_v128_load(lanes + i), wasm_i16x8_splat(mask));
      return wasm_i16x8_eq(x, wasm_i16x8_splat(value));
    };
    auto half = [&](unsigned i) {
      return unsigned(wasm_i8x16_bitmask(wasm_i8x16_narrow_i16x8(part(i), part(i + 8))));
    };
    return half(0) | (half(16) << 16);
#else
    unsigned result = 0;
    for (unsigned i = 0; i < 32; ++i)
      result |= unsigned((lanes[i] & mask) == value) << i;
    return result;
#endif
  }
  static constexpr unsigned fp(Word q) { return unsigned(q) & (live - 1); }
  unsigned matches(Word q) const { return equal(summary - 1, live | fp(q)); }
  bool matches(unsigned lane, Word q) const {
    return !((lanes[lane] ^ (live | unsigned(q))) & (summary - 1));
  }
  unsigned vacant() const { return equal(live, 0); }
  bool occupied(unsigned lane) const { return lanes[lane] & live; }

  // Speculate on the first match, else on 32 above the first vacancy.
  // A full bucket without a match uses lane zero, again from 32 up.
  // Commit must recheck it. On Arm, GCC would otherwise call this once
  // per key and spill the loop around it.
  [[gnu::always_inline]] unsigned preferred(Word q) const {
#if defined(__aarch64__) && defined(__ARM_NEON)
    // The top bits rank a match (01), vacancy (10) and mismatch (11).
    // A vacant lane always differs from the live target. Use its index
    // to break ties and reduce once instead of extracting two bitmaps.
    const auto target = vdupq_n_u16(live | fp(q));
    const uint16x8_t offsets{0, 1, 2, 3, 4, 5, 6, 7};
    auto rank = [&](unsigned i) {
      auto x = vld1q_u16(lanes + i);
      auto different = vtstq_u16(veorq_u16(x, target), vdupq_n_u16(summary - 1));
      auto indices = vaddq_u16(offsets, vdupq_n_u16(i));
      auto indexed = vbslq_u16(vdupq_n_u16(live), x, indices);
      return vsliq_n_u16(indexed, different, 15);
    };
    auto lo = vminq_u16(rank(0), rank(8));
    auto hi = vminq_u16(rank(16), rank(24));
    auto best = vminvq_u16(vminq_u16(lo, hi));
    return (best & 31) | (best >> 15 << 5);
#else
    return std::countr_zero(Word(matches(q)) | Word(vacant()) << 32);
#endif
  }

  // Each summary bit belongs to the entire bucket, independent of lane occupancy.
  // Up to three low fingerprint bits can also be address bits. In
  // that case q & 31 would select just four bits within the bucket.
  static unsigned bit(Word q) { return (q >> 3) & 31; }
  bool maybe(Word q) const { return lanes[bit(q)] & summary; }
  void mark(Word q) { lanes[bit(q)] |= summary; }
  void publish(unsigned i, Word q) { lanes[i] = (lanes[i] & summary) | live | fp(q); }
  void erase(unsigned i) { lanes[i] &= summary; }
};
static_assert(sizeof(Ctrl) == 64);

// Keep the first n occupied lanes when a scan fragment or a new
// destination has room for only part of the bucket.
inline unsigned first_lanes(unsigned mask, unsigned n) noexcept {
#if defined(__BMI2__)
  return _pdep_u32(unsigned(ones(n)), mask);
#else
  for (auto k = unsigned(std::popcount(mask)); k > n; --k)
    mask ^= std::bit_floor(mask);
  return mask;
#endif
}
}  // namespace ikea::ht::detail
