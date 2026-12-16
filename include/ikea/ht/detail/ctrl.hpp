// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.hpp"
#if defined(__SSE2__)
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

  template <uint16_t mask>
  unsigned equal(uint16_t value) const {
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
#else
    unsigned result = 0;
    for (unsigned i = 0; i < 32; ++i)
      result |= unsigned((lanes[i] & mask) == value) << i;
    return result;
#endif
  }
  static constexpr unsigned fp(Word q) { return unsigned(q) & (live - 1); }
  unsigned matches(Word q) const { return equal<summary - 1>(live | fp(q)); }
  bool matches(unsigned lane, Word q) const {
    return (lanes[lane] & (summary - 1)) == (live | fp(q));
  }
  unsigned vacant() const { return equal<live>(0); }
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

struct BackCtrl {
  uint8_t tags[15], continued;
  unsigned equal(uint8_t tag) const {
#if defined(__SSE2__)
    auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(this));
    return unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_set1_epi8(char(tag))))) & 0x7fff;
#else
    unsigned result = 0;
    for (unsigned i = 0; i < 15; ++i)
      result |= unsigned(tags[i] == tag) << i;
    return result;
#endif
  }
};
static_assert(sizeof(BackCtrl) == 16);
}  // namespace ikea::ht::detail
