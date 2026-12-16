// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstring>  // IWYU pragma: keep  (scalar lane copies)
#if defined(__BMI2__) || defined(__AVX512BW__)
#include <immintrin.h>
#endif

#include "control.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// Split a source ctrl by fingerprint residue and by the next region bit.
// With f = 3q + r and f < 2^14, (21845*f + 5461) mod 2^16 is
// 21845*r + (5461-q). Bits 14 and 15 therefore separate the residues.
inline unsigned thirds(const Ctrl& in, unsigned threshold) noexcept {
#if defined(__AVX512BW__)
  auto f = _mm512_and_si512(_mm512_load_si512(in.lanes), _mm512_set1_epi16(Ctrl::live - 1));
  auto x =
      _mm512_add_epi16(_mm512_mullo_epi16(f, _mm512_set1_epi16(21845)), _mm512_set1_epi16(5461));
  return _mm512_cmpge_epu16_mask(x, _mm512_set1_epi16(short(threshold << 14)));
#else
  unsigned result = 0;
  for (unsigned i = 0; i < 32; ++i)
    result |= unsigned(Ctrl::fp(in.lanes[i]) % 3 >= threshold) << i;
  return result;
#endif
}
inline unsigned fp_bit(const Ctrl& in, unsigned bit) noexcept {
#if defined(__AVX512BW__)
  return _mm512_test_epi16_mask(_mm512_load_si512(in.lanes), _mm512_set1_epi16(1 << bit));
#else
  unsigned result = 0;
  for (unsigned i = 0; i < 32; ++i)
    result |= ((in.lanes[i] >> bit) & 1u) << i;
  return result;
#endif
}

// Fill the contiguous tail only. Earlier moves and intervening edits
// may have populated the destination. Leave excess lanes to the exact
// mover, which can fill holes or allocate back storage.
inline unsigned append_packed(Ctrl& in, const byte* input, unsigned bits, Ctrl& out, byte* output,
                              unsigned stride) noexcept {
  unsigned start = std::bit_width(~out.vacant());
  if (!bits || start == 32)
    return 0;
  unsigned count = std::popcount(bits);
  if (count > 32 - start) {
    count = 32 - start;
#if defined(__BMI2__)
    bits = _pdep_u32(unsigned(ones(count)), bits);
#else
    while (unsigned(std::popcount(bits)) > count)
      bits ^= std::bit_floor(bits);
#endif
  }
  output += start * stride;
#if defined(__AVX512VBMI2__) && defined(__AVX512BW__) && defined(__BMI2__)
  // A ctrl summary belongs to its original bucket on both sides.
  auto group = _mm512_load_si512(in.lanes);
  auto filter = _mm512_set1_epi16(short(Ctrl::summary));
  auto rows = _mm512_maskz_compress_epi16(bits, _mm512_andnot_si512(filter, group));
  auto mask = __mmask32(ones(count));
  auto* tail = out.lanes + start;
  auto keep = _mm512_maskz_loadu_epi16(mask, tail);
  _mm512_mask_storeu_epi16(tail, mask, _mm512_or_si512(keep, rows));
  if (stride) {
    // Expand one selection bit per record into one per byte. Blocks
    // contain only whole slots and masked accesses stay inside the range.
    unsigned block = 64 / stride;
    Word record = ones(stride), starts = ones(block * stride) / record;
    for (unsigned i = 0; i < 32; i += block) {
      auto lanes = _pdep_u64(bits >> i, starts) * record;
      auto bytes = _mm512_maskz_loadu_epi8(lanes, input + i * stride);
      _mm512_mask_compressstoreu_epi8(output, lanes, bytes);
      output += std::popcount(lanes);
    }
  }
  _mm512_store_si512(in.lanes, _mm512_mask_mov_epi16(group, bits, _mm512_and_si512(filter, group)));
#else
  for (auto m = bits; m; m &= m - 1) {
    unsigned i = std::countr_zero(m);
    std::memcpy(output, input + i * stride, stride);
    output += stride;
    out.publish(start++, in.lanes[i]);
    in.erase(i);
  }
#endif
  return count;
}
}  // namespace ikea::ht::detail
