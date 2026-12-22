// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace ikea::ht::detail {
using Word = std::uint64_t;
using Words = std::span<const Word>;
static_assert(std::endian::native == std::endian::little, "IkeaHT requires little-endian storage");
using std::byte;
using std::size_t;
using std::uint16_t;
using std::uint32_t;
using std::uint8_t;

constexpr Word ones(unsigned bits) {
  return bits == 64 ? ~Word{} : (Word{1} << bits) - 1;
}

// The index of the lowest set bit in a nonzero mask. Zen 5 delays tzcnt
// until the last value of its output register is ready. A loop that also
// loads into that register then waits for each cache miss in turn. GCC
// clears the register first. Clang 21 does not.
inline unsigned first_bit(Word mask) {
#if defined(__clang__) && defined(__x86_64__)
  Word i = 0;
  __asm__("tzcnt %1, %0" : "+r"(i) : "r"(mask) : "cc");
  return unsigned(i);
#else
  return unsigned(std::countr_zero(mask));
#endif
}

// The byte copy includes padding, so accept only types whose representation
// is known. Scalar floats deliberately keep distinct encodings such as ±0.
template <class T>
concept Payload = std::is_same_v<T, std::remove_cv_t<T>> && std::is_trivially_copyable_v<T> &&
                  std::is_copy_constructible_v<T> && std::is_move_constructible_v<T> &&
                  sizeof(T) <= sizeof(Word) &&
                  (std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>);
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

struct Record {
  Word code, value;
};

struct Answer {
  Word value = 0;
  bool found = false;
};
}  // namespace ikea::ht::detail
