// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace lab::text {
constexpr size_t length = 12;
constexpr uint64_t mask = (uint64_t{1} << (5 * length)) - 1;

// Fold ASCII case. A sentinel is a real symbol, including for every digit
// and for each non-ASCII byte. Only a record boundary breaks a sequence.
inline constexpr auto alphabet = [] {
  std::array<uint8_t, 256> codes{};
  codes.fill(31);
  for (unsigned i = 0; i < 26; ++i)
    codes['A' + i] = codes['a' + i] = i;
  std::string_view punctuation = " .,'-";
  for (unsigned i = 0; i < punctuation.size(); ++i)
    codes[static_cast<unsigned char>(punctuation[i])] = 26 + i;
  return codes;
}();

class Grams {
  std::string_view bytes_;
  uint64_t code_ = 0;
  size_t next_ = 0;

 public:
  // Read one gram. The caller must stop when remaining() reaches zero.
  uint64_t next() {
    unsigned char c = bytes_[next_++];
    return code_ = ((code_ << 5) | alphabet[c]) & mask;
  }
  explicit Grams(std::string_view input) : bytes_(input) {
    while (next_ < std::min(bytes_.size(), length - 1))
      next();
  }
  size_t remaining() const { return bytes_.size() - next_; }
  size_t take(std::span<uint64_t> output) {
    size_t n = std::min(output.size(), remaining());
    for (size_t i = 0; i < n; ++i)
      output[i] = next();
    return n;
  }
};
}  // namespace lab::text
