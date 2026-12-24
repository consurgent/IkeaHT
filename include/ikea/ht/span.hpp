// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "detail/compiler.hpp"

#if IKEAHT_CXX20
#include <span>

namespace ikea::ht {
using std::span;
}  // namespace ikea::ht
#else
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace ikea::ht {
/// Borrow a read-only column in C++17. The storage must outlive the view's
/// use. In C++20 and later, ht::span is the standard span itself.
template <class T>
class span {
  static_assert(std::is_const_v<T>, "use ht::span<const T> for input columns");
  T* ptr = nullptr;
  std::size_t n = 0;

 public:
  constexpr span() noexcept = default;
  // Converting an array of derived objects to one of bases would change
  // the stride. Allow qualification conversions only, as std::span does.
  template <class U, std::enable_if_t<std::is_convertible_v<U (*)[], T (*)[]>, int> = 0>
  constexpr span(U* data, std::size_t count) noexcept : ptr(data), n(count) {}
  template <class R, class P = decltype(std::data(std::declval<const R&>())),
            class N = decltype(std::size(std::declval<const R&>())),
            std::enable_if_t<std::is_pointer_v<P> && std::is_integral_v<N> &&
                                 std::is_convertible_v<std::remove_pointer_t<P> (*)[], T (*)[]>,
                             int> = 0>
  constexpr span(const R& r) noexcept(noexcept(std::data(r)) && noexcept(std::size(r)))
      : span(std::data(r), std::size_t(std::size(r))) {}
  constexpr T* data() const noexcept { return ptr; }
  constexpr std::size_t size() const noexcept { return n; }
  constexpr bool empty() const noexcept { return !n; }
  constexpr T* begin() const noexcept { return ptr; }
  constexpr T* end() const noexcept { return ptr + n; }
  constexpr T& operator[](std::size_t i) const noexcept { return ptr[i]; }
  constexpr span first(std::size_t count) const noexcept { return {ptr, count}; }
  constexpr span last(std::size_t count) const noexcept { return {ptr + (n - count), count}; }
  constexpr span subspan(std::size_t i) const noexcept { return {ptr + i, n - i}; }
  constexpr span subspan(std::size_t i, std::size_t count) const noexcept {
    return {ptr + i, count};
  }
};
}  // namespace ikea::ht
#endif
