// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "word.hpp"

namespace ikea::ht::detail {
constexpr unsigned wave_limit = 256;

// Box columns and private columns present the same view to an executor.
// On return the operand column holds any requested answers. A scan
// fills all three columns from scratch.
struct Wave {
  Word* codes;
  Word* values;
  uint8_t* found;
  unsigned size;
  void answer(unsigned i, Answer a) const {
    values[i] = a.value;
    found[i] = a.found;
  }
  void append(Record r) {
    codes[size] = r.code;
    answer(size++, {r.value, true});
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
