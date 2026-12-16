// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <limits>
#include <new>
#include <type_traits>
#if (defined(__unix__) || defined(__APPLE__)) && !defined(__wasm__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace ikea::ht::detail {
using std::byte;
using std::size_t;

// Large front arrays start on demand-zero pages. A reservation owns
// its entire virtual interval until all users of the generation retire.
template <class T>
class Pages {
  static_assert(std::is_trivial_v<T> && alignof(T) <= 64);
  T* first = nullptr;
  size_t bytes = 0;
  bool mapped() const noexcept {
#if defined(MAP_ANONYMOUS) && !defined(__wasm__)
    return bytes >= 32 * 1024;
#else
    return false;
#endif
  }

 public:
  static constexpr size_t quantum = 64 * 1024;
  explicit Pages(size_t count) {
    if (count > std::numeric_limits<size_t>::max() / sizeof(T))
      throw std::bad_array_new_length();
    bytes = sizeof(T) * count;
#if defined(MAP_ANONYMOUS) && !defined(__wasm__)
    if (mapped()) {
      auto p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (p == MAP_FAILED)
        throw std::bad_alloc();
      // Start the objects without a write to each page.
      first = ::new (p) T[count];
      return;
    }
#endif
    first = new T[count]();
  }
  ~Pages() {
#if defined(MAP_ANONYMOUS) && !defined(__wasm__)
    if (mapped()) {
      munmap(first, bytes);
      return;
    }
#endif
    delete[] first;
  }
  Pages(const Pages&) = delete;
  Pages& operator=(const Pages&) = delete;
  T* data() const noexcept { return first; }
  T& operator[](size_t i) const noexcept { return first[i]; }

  // Populate only whole pages belonging to this owner. An unsupported
  // hint, even after partial success, leaves ordinary faults in charge.
  bool prepare_write(size_t offset, size_t length) noexcept {
#if defined(__linux__) && defined(MADV_POPULATE_WRITE) && defined(MAP_ANONYMOUS)
    assert(offset <= bytes && length <= bytes - offset);
    static const size_t page = size_t(sysconf(_SC_PAGESIZE));
    if (mapped() && std::has_single_bit(page) && (offset | length) % page == 0)
      return madvise(reinterpret_cast<byte*>(first) + offset, length, MADV_POPULATE_WRITE) == 0;
#else
    (void)offset;
    (void)length;
#endif
    return false;
  }

  // Consume up to one chunk of dead bytes in [cursor,end). Leave both
  // shared edge pages intact. The cursor always stops at a page boundary
  // unless the entire range is finished.
  size_t discard(size_t cursor, size_t end, bool finish) noexcept {
    assert(cursor <= end && end <= bytes);
#if defined(MAP_ANONYMOUS) && defined(MADV_DONTNEED) && !defined(__wasm__)
    if (mapped()) {
      static const size_t page = size_t(sysconf(_SC_PAGESIZE));
      if (std::has_single_bit(page) && page <= quantum) {
        size_t from = cursor + (size_t(0) - cursor) % page;
        size_t to = end - end % page;
        if (to <= from)
          return finish ? end : cursor;
        if (!finish && to - from < quantum)
          return cursor;
        size_t n = std::min(to - from, quantum);
        madvise(reinterpret_cast<byte*>(first) + from, n, MADV_DONTNEED);
        return finish && n == to - from ? end : from + n;
      }
    }
#else
    (void)cursor;
    (void)finish;
#endif
    return end;
  }
};
}  // namespace ikea::ht::detail
