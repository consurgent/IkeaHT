// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <exception>

#include "word.hpp"

namespace ikea::ht::detail {
constexpr unsigned wave_limit = 256;

// Box columns and private columns present the same view to an executor.
// On return the operand column holds any requested answers. A scan
// supplies both columns and every row is present. Wide x86 targets can
// invert a column of codes on the owner. Narrower targets do better
// reconstructing each key during delivery.
struct Wave {
#if defined(__AVX2__)
  static constexpr bool scan_keys = true;
#else
  static constexpr bool scan_keys = false;
#endif
  // Marks a row in found that has no answer, because its request failed.
  static constexpr uint8_t failed = 2;
  Word* codes;
  Word* values;
  uint8_t* found;
  unsigned size;
  void answer(unsigned i, Answer a) const {
    values[i] = a.value;
    found[i] = a.found;
  }
};

// The requests of one reply that could not allocate, and the first
// reason. Call add only while handling an exception.
struct Failures {
  unsigned count = 0;
  std::exception_ptr error;
  void add(Wave w, unsigned i) noexcept {
    w.found[i] = Wave::failed;
    ++count;
    if (!error)
      error = std::current_exception();
  }
};

template <unsigned capacity>
struct Columns {
  Word codes[capacity], values[capacity];
  uint8_t found[capacity];
  Wave view(unsigned n) { return {codes, values, found, n}; }
};
using Scratch = Columns<wave_limit>;
}  // namespace ikea::ht::detail
