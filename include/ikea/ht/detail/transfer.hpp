// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstring>  // IWYU pragma: keep  (scalar lane copies)
#if defined(__BMI2__)
#include <immintrin.h>
#endif

#include "control.hpp"
#include "layout.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// Split a source ctrl by fingerprint residue and by the next region bit.
// With f = 3q + r and f < 2^14, (21845*f + 5461) mod 2^16 is
// 21845*r + (5461-q). Bits 14 and 15 therefore separate the residues.
inline unsigned thirds(const Ctrl& in, unsigned threshold) noexcept {
  Ctrl residues;
  for (unsigned i = 0; i < Layout::lanes; ++i)
    residues.lanes[i] = uint16_t(21845 * Ctrl::fp(in.lanes[i]) + 5461);
  return ~residues.equal(threshold == 1 ? 0xc000 : 0x8000, 0);
}
inline unsigned fp_bit(const Ctrl& in, unsigned bit) noexcept {
  return ~in.equal(uint16_t(1u << bit), 0);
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
    bits = first_lanes(bits, count);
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
      // Keep compression separate from the store. A memory destination
      // is particularly expensive on Zen 4.
      auto n = std::popcount(lanes);
      auto packed = _mm512_maskz_compress_epi8(lanes, bytes);
      _mm512_mask_storeu_epi8(output, ones(n), packed);
      output += n;
    }
  }
  _mm512_store_si512(in.lanes, _mm512_mask_mov_epi16(group, bits, _mm512_and_si512(filter, group)));
#else
  for (auto m = bits; m; m &= m - 1) {
    unsigned i = std::countr_zero(m);
    // A packed slot fits in 13 bytes. Copy its ends with two fixed
    // widths, allowing overlap within the slot and no access outside.
    const byte* slot = input + i * stride;
    auto ends = [&](unsigned n) {
      std::memcpy(output, slot, n);
      std::memcpy(output + stride - n, slot + stride - n, n);
    };
    if (stride >= 8)
      ends(8);
    else if (stride >= 4)
      ends(4);
    else if (stride >= 2)
      ends(2);
    else if (stride)
      *output = *slot;
    output += stride;
    out.publish(start++, in.lanes[i]);
    in.erase(i);
  }
#endif
  return count;
}
}  // namespace ikea::ht::detail
