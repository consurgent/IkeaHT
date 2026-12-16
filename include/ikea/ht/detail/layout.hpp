// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#if defined(__AVX512BW__) && defined(__AVX512VL__)
#include <immintrin.h>
#endif

namespace ikea::ht::detail {
using Word = std::uint64_t;
static_assert(std::endian::native == std::endian::little, "IkeaHT requires little-endian storage");
using std::byte;
using std::size_t;
using std::uint16_t;
using std::uint32_t;
using std::uint8_t;

constexpr unsigned wave_limit = 256;
constexpr Word ones(unsigned bits) {
  return bits == 64 ? ~Word{} : (Word{1} << bits) - 1;
}

// Represent fixed-width payloads by their bits. Equality of keys is bit equality.
template <class T>
concept Payload = std::is_trivially_copyable_v<T> && sizeof(T) <= sizeof(Word);
template <class T>
concept ValueType = Payload<T> || std::is_same_v<T, void>;
template <Payload T>
Word bits(const T& x) noexcept {
  Word w = 0;
  std::memcpy(&w, &x, sizeof(T));
  return w;
}
template <Payload T>
T object(Word w) noexcept {
  byte b[sizeof(T)];
  std::memcpy(b, &w, sizeof(T));
  return std::bit_cast<T>(b);
}

constexpr Word scatter(Word x) {
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

// The folds preserve the highest varying bit above 24. Inside each 24-bit
// block odd multiplication and the xor-shift are both permutations.
class Permutation {
  static constexpr uint32_t mask = 0xffffff, factor = 0x85ebca6b;
  static constexpr uint32_t inverse(uint32_t x) {
    uint32_t y = 1;
    for (unsigned i = 0; i != 5; ++i)
      y *= 2 - x * y;
    return y;
  }
  static constexpr uint32_t fold(Word x) {
    return uint32_t(((x >> 24) * 0x9e3779b97f4a7c15ull) >> 40);
  }
  static constexpr uint32_t shuffle(uint32_t x) { return x ^ (x >> 12); }
  uint32_t multiplier, undo;

 public:
  explicit constexpr Permutation(Word seed)
      : multiplier(uint32_t(scatter(seed)) | 1), undo(inverse(multiplier)) {}
  constexpr Word operator()(Word key) const {
    auto x = key ^ (key >> 13);
    x ^= x >> 26;
    auto lo = shuffle(((uint32_t(x) ^ fold(x)) * multiplier) & mask);
    return (x & ~Word{mask}) | shuffle((lo * factor) & mask);
  }
  constexpr Word key(Word code) const {
    auto lo = shuffle(code & mask) * inverse(factor) & mask;
    lo = shuffle(lo) * undo & mask;
    Word x = (code & ~Word{mask}) | (lo ^ fold(code));
    x ^= x >> 13;
    return x ^ (x >> 52);
  }
};

struct Layout {
  static constexpr unsigned lanes = 32, target = 26, fp_bits = 14;
  static constexpr unsigned region_bits = 10, regular = 1 << region_bits;
  static constexpr unsigned expanded = regular * 3 / 2;
  static constexpr unsigned max_regions = 1u << (31 - region_bits);
  unsigned regions, buckets, mask, shift;

  constexpr Layout(unsigned r, bool half)
      : regions(r),
        buckets(half ? expanded : regular),
        mask(r * regular - 1),
        shift(std::bit_width(mask)) {
    if (!std::has_single_bit(r) || r > max_regions)
      throw std::length_error("unsupported front yard size");
  }

  static constexpr Layout reserve(size_t count, unsigned workers = 1) {
    constexpr Word per = expanded * target;
    Word need = std::max<Word>(workers, count / per + (count % per != 0));
    if (need > max_regions)
      throw std::length_error("IkeaHT reservation is too large");
    unsigned r = std::bit_ceil(unsigned(need));
    return {r, count > Word(r) * regular * target};
  }
  constexpr size_t groups() const { return size_t(regions) * buckets; }
  constexpr bool half() const { return buckets == expanded; }
  constexpr Layout next() const {
    Layout result(regions << half(), !half());
    // Let up to three address bits overlap the fingerprint so most
    // steps preserve all packed records. At least eleven bits still
    // distinguish entries within a bucket.
    if (result.shift - shift <= 3)
      result.shift = shift;
    return result;
  }
  constexpr unsigned region(Word code) const {
    return unsigned(code >> region_bits) & (regions - 1);
  }
  // At a half step (even,odd) split into three. The middle bucket
  // contains only even with residue 2 and odd with residue 0.
  constexpr unsigned bucket(Word code) const {
    unsigned b = unsigned(code) & mask;
    unsigned f = unsigned(code >> shift) & unsigned(ones(fp_bits));
    return half() ? b + ((b + f % 3) >> 1) : b;
  }
  constexpr Word code(unsigned bucket, unsigned fp, Word suffix) const {
    if (half()) {
      unsigned digit = bucket % 3;
      bucket = 2 * (bucket / 3) + (digit == 2 || (digit == 1 && fp % 3 == 0));
    }
    return bucket | ((fp | (suffix << fp_bits)) << shift);
  }
};

// The low region bits are stable across every half step. A team
// distributes one period, then repeats the same assignment for children.
struct Assignment {
  unsigned workers, period;
  unsigned owner(Word code) const {
    auto stripe = unsigned(code >> Layout::region_bits) & (period - 1);
    // The period is the region count of a generation, always a power
    // of two. The team size itself need not be a power of two.
    return unsigned((Word(stripe) * workers) >> std::countr_zero(period));
  }
  unsigned boundary(unsigned worker) const {
    return unsigned((Word(worker) * period + workers - 1) / workers);
  }
};

struct Stripes {
  unsigned first = 0, last = 1, period = 1;
  Stripes() = default;
  Stripes(Assignment a, unsigned i)
      : first(a.boundary(i)), last(a.boundary(i + 1)), period(a.period) {}
  unsigned next(unsigned i) const {
    return i + 1 + (((i & (period - 1)) + 1 == last) ? period - last + first : 0);
  }
};

struct Range {
  Word lo = ~Word{}, hi = 0;
  void add(Word x) {
    lo = std::min(lo, x);
    hi = std::max(hi, x);
  }
};

struct Field {
  Word base, mask;
  unsigned bytes;
  bool operator==(const Field&) const = default;
  bool fits(Word x) const { return x - base <= mask; }
  static Field pack(Range r, unsigned minimum = 0) {
    if (r.hi < r.lo)
      r = {0, 0};
    unsigned bytes = std::max(minimum, unsigned(std::bit_width(r.hi - r.lo) + 7) / 8);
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
  bool operator==(const Packing&) const = default;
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
}  // namespace ikea::ht::detail
