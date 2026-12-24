// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <stdexcept>

#include "word.hpp"

namespace ikea::ht::detail {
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
#if IKEAHT_CXX20
  bool operator==(const Permutation&) const = default;
#else
  constexpr bool operator==(const Permutation& other) const noexcept {
    return multiplier == other.multiplier && undo == other.undo;
  }
  constexpr bool operator!=(const Permutation& other) const noexcept { return !(*this == other); }
#endif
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
        shift(bit_width(mask)) {
    if (!has_single_bit(r) || r > max_regions)
      throw std::length_error("unsupported front yard size");
  }

  static constexpr void check_workers(unsigned n) {
    if (!n || n > max_regions)
      throw std::invalid_argument("unsupported shard count");
  }
  static constexpr Layout reserve(size_t count, unsigned workers = 1) {
    check_workers(workers);
    constexpr Word per = expanded * target;
    Word need = std::max<Word>(workers, count / per + (count % per != 0));
    if (need > max_regions)
      throw std::length_error("IkeaHT reservation is too large");
    unsigned r = bit_ceil(unsigned(need));
    return {r, count > Word(r) * regular * target};
  }
  constexpr size_t groups() const { return size_t(regions) * buckets; }
  constexpr bool half() const { return buckets == expanded; }
  constexpr Layout next() const {
    Layout result(regions << unsigned(half()), !half());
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
  // All lanes in a bucket share their low address bits except in
  // the middle of a triple. There the fingerprint decides the last bit.
  struct Origin {
    unsigned base, shift;
    bool middle;
    constexpr Word code(unsigned fp, Word suffix) const {
      unsigned low = base | (middle && fp % 3 == 0);
      return low | ((fp | (suffix << fp_bits)) << shift);
    }
  };
  constexpr Origin origin(unsigned bucket) const {
    if (!half())
      return {bucket, shift, false};
    unsigned digit = bucket % 3;
    return {2 * (bucket / 3) + (digit == 2), shift, digit == 1};
  }
};

// The low region bits are stable across every half step. A team
// distributes one period, then repeats the same assignment for children.
struct Assignment {
  unsigned workers, period;
#if IKEAHT_CXX20
  bool operator==(const Assignment&) const = default;
#else
  constexpr bool operator==(const Assignment& other) const noexcept {
    return workers == other.workers && period == other.period;
  }
  constexpr bool operator!=(const Assignment& other) const noexcept { return !(*this == other); }
#endif
  unsigned owner(Word code) const {
    auto stripe = unsigned(code >> Layout::region_bits) & (period - 1);
    // The period is the region count of a generation, always a power
    // of two. The team size itself need not be a power of two.
    return unsigned((Word(stripe) * workers) >> countr_zero(period));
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
}  // namespace ikea::ht::detail
