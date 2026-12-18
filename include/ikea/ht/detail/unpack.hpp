// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#if defined(__AVX512BW__)
#include <immintrin.h>
#endif

#include "control.hpp"
#include "layout.hpp"
#include "packing.hpp"
#include "transfer.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// A migration needs individual records. A scan can reuse the same
// addresses, packing and low bits across all live lanes in the bucket.
struct Decoder {
  const Ctrl& ctrl;
  const byte* slots;
  Packing fmt;
  Layout::Origin origin;

  Record at(unsigned lane) const {
    auto fp = Ctrl::fp(ctrl.lanes[lane]);
    auto* slot = slots + lane * fmt.stride;
    return {origin.code(fp, fmt.suffix(slot)), fmt.read(slot)};
  }

  void unpack(unsigned mask, Word* codes, Word* values) const {
#if defined(__AVX512BW__)
    auto repeat = [](Word x) { return _mm512_set1_epi64(x); };
    auto step = _mm512_set_epi32(7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0, 0);
#if defined(__AVX512VBMI__)
    // In each output word select eight consecutive bytes starting at
    // that record's offset. The field masks remove any surplus bytes.
    auto starts = _mm512_mullo_epi32(step, _mm512_set1_epi8(fmt.stride));
    auto keys = _mm512_add_epi8(starts, repeat(0x0706050403020100ull));
    auto data = _mm512_add_epi8(keys, _mm512_set1_epi8(fmt.key.bytes));
#else
    auto offsets = _mm512_cvtepi64_epi32(_mm512_mullo_epi32(step, _mm512_set1_epi32(fmt.stride)));
#endif
    // Middle buckets use residue zero for the odd origin.
    unsigned odd = origin.middle ? ~thirds(ctrl, 1) : 0;
    for (unsigned i = 0; mask; mask >>= 8, odd >>= 8, i += 8) {
      auto live = __mmask8(mask);
      if (!live)
        continue;
      auto* block = slots + i * fmt.stride;
#if defined(__AVX512VBMI__)
      // Eight slots occupy at most 104 bytes. The region guard covers
      // the last load even at stride zero. No neighboring owner's data
      // can be read.
      auto lo = _mm512_loadu_si512(block);
      auto hi = fmt.stride > 8 ? _mm512_loadu_si512(block + 64) : lo;
      auto k = _mm512_permutex2var_epi8(lo, keys, hi);
      auto v = _mm512_permutex2var_epi8(lo, data, hi);
#else
      auto k = _mm512_i32gather_epi64(offsets, block, 1);
      auto v = _mm512_i32gather_epi64(offsets, block + fmt.key.bytes, 1);
#endif
      auto field = [&](Field f, __m512i x) {
        return _mm512_add_epi64(repeat(f.base), _mm512_and_si512(repeat(f.mask), x));
      };
      auto lanes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl.lanes + i));
      auto fp = _mm_and_si128(lanes, _mm_set1_epi16(Ctrl::live - 1));
      auto low =
          _mm512_mask_add_epi64(repeat(origin.base), __mmask8(odd), repeat(origin.base), repeat(1));
      auto suffix = _mm512_slli_epi64(field(fmt.key, k), Layout::fp_bits);
      auto q = _mm512_or_si512(suffix, _mm512_cvtepu16_epi64(fp));
      auto high = _mm512_sll_epi64(q, _mm_cvtsi32_si128(origin.shift));
      // Compact in registers. Some cores, notably Zen 4, pay much
      // more for the memory form of compress. Write exactly n rows.
      auto n = std::popcount(unsigned(live));
      auto output = __mmask8(ones(n));
      _mm512_mask_storeu_epi64(codes, output,
                               _mm512_maskz_compress_epi64(live, _mm512_or_si512(low, high)));
      _mm512_mask_storeu_epi64(values, output,
                               _mm512_maskz_compress_epi64(live, field(fmt.value, v)));
      codes += n;
      values += n;
    }
#else
    for (; mask; mask &= mask - 1) {
      auto row = at(std::countr_zero(mask));
      *codes++ = row.code;
      *values++ = row.value;
    }
#endif
  }
};
}  // namespace ikea::ht::detail
