// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "compiler.hpp"

#if IKEAHT_CXX20
#include <bit>
#define IKEAHT_HAS_BIT_CAST 1

namespace ikea::ht::detail {
using std::bit_cast;
using std::bit_ceil;
using std::bit_floor;
using std::bit_width;
using std::countr_one;
using std::countr_zero;
using std::has_single_bit;
using std::popcount;
static_assert(std::endian::native == std::endian::little, "IkeaHT requires little-endian storage");
}  // namespace ikea::ht::detail
#else
#include <cstring>
#include <limits>
#include <type_traits>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "IkeaHT requires little-endian storage");
#elif !defined(_WIN32)
#error Cannot determine byte order. IkeaHT requires little-endian storage.
#endif

namespace ikea::ht::detail {
// Prefer the compiler's bit cast so even a deleted or throwing default
// constructor is fine. Older C++17 compilers can copy into a live object
// only when creating it is trivial. Never alias storage as an unstarted T.
#if defined(_MSC_VER) && !defined(__clang__)
#define IKEAHT_HAS_BIT_CAST 1
#elif defined(__has_builtin)
#define IKEAHT_HAS_BIT_CAST __has_builtin(__builtin_bit_cast)
#else
#define IKEAHT_HAS_BIT_CAST 0
#endif
template <class T, class U>
T bit_cast(const U& x) noexcept {
  static_assert(sizeof(T) == sizeof(U));
#if IKEAHT_HAS_BIT_CAST
  return __builtin_bit_cast(T, x);
#else
  if constexpr (std::is_trivially_default_constructible_v<T>) {
    T value;
    std::memcpy(static_cast<void*>(&value), &x, sizeof(T));
    return value;
  } else {
    static_assert(std::is_trivially_default_constructible_v<T>,
                  "this C++17 compiler needs a trivially default-constructible IkeaHT payload");
  }
#endif
}

template <class T>
constexpr bool has_single_bit(T x) noexcept {
  return x && !(x & (x - 1));
}

// Only unsigned masks up to 64 bits reach these helpers. In particular,
// a miss in Reader needs countr_zero(0u) == 32, even on a 64-bit target.
#if defined(_MSC_VER) && !defined(__clang__)
template <class T>
constexpr int bit_width(T x) noexcept {
  if (__builtin_is_constant_evaluated()) {
    int width = 0;
    for (; x; x >>= 1)
      ++width;
    return width;
  }
  unsigned long i = 0;
  if constexpr (sizeof(T) <= 4)
    return _BitScanReverse(&i, static_cast<unsigned long>(x)) ? int(i) + 1 : 0;
  else
    return _BitScanReverse64(&i, x) ? int(i) + 1 : 0;
}
template <class T>
constexpr int countr_zero(T x) noexcept {
  constexpr int width = std::numeric_limits<T>::digits;
  if (__builtin_is_constant_evaluated())
    return x ? bit_width(T(x & (~x + 1))) - 1 : width;
#if defined(_M_X64) && defined(__AVX2__)
  // MSVC's AVX2 target has TZCNT. Fill the unused high bits so an
  // empty narrow mask returns its own width.
  if constexpr (sizeof(T) <= 4)
    return int(_tzcnt_u32(unsigned(x) | ~unsigned(std::numeric_limits<T>::max())));
  else
    return int(_tzcnt_u64(x));
#else
  if (!x)
    return width;
  unsigned long i = 0;
  if constexpr (sizeof(T) <= 4)
    _BitScanForward(&i, static_cast<unsigned long>(x));
  else
    _BitScanForward64(&i, x);
  return int(i);
#endif
}
// Baseline x64 does not guarantee POPCNT. Count pairs, nibbles, then
// bytes in parallel so a full bucket costs as little as a sparse one.
template <class T>
constexpr int popcount(T x) noexcept {
  unsigned long long m = x;
  m -= (m >> 1) & 0x5555555555555555ULL;
  m = (m & 0x3333333333333333ULL) + ((m >> 2) & 0x3333333333333333ULL);
  m = (m + (m >> 4)) & 0x0f0f0f0f0f0f0f0fULL;
  return int((m * 0x0101010101010101ULL) >> 56);
}
#else
template <class T>
constexpr int bit_width(T x) noexcept {
  if (!x)
    return 0;
  if constexpr (sizeof(T) <= sizeof(unsigned))
    return std::numeric_limits<unsigned>::digits - __builtin_clz(x);
  else
    return std::numeric_limits<unsigned long long>::digits - __builtin_clzll(x);
}
template <class T>
constexpr int countr_zero(T x) noexcept {
  if (!x)
    return std::numeric_limits<T>::digits;
  if constexpr (sizeof(T) <= sizeof(unsigned))
    return __builtin_ctz(x);
  else
    return __builtin_ctzll(x);
}
template <class T>
constexpr int popcount(T x) noexcept {
  if constexpr (sizeof(T) <= sizeof(unsigned))
    return __builtin_popcount(x);
  else
    return __builtin_popcountll(x);
}
#endif
template <class T>
constexpr int countr_one(T x) noexcept {
  return countr_zero(T(~x));
}
template <class T>
constexpr T bit_ceil(T x) noexcept {
  return x <= 1 ? T(1) : T(1) << bit_width(T(x - 1));
}
template <class T>
constexpr T bit_floor(T x) noexcept {
  return x ? T(1) << (bit_width(x) - 1) : 0;
}
}  // namespace ikea::ht::detail
#endif
