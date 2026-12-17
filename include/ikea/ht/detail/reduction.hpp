// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cassert>
#include <memory>
#include <new>

#include "../types.hpp"
#include "session.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// In a grouped delivery the wave counts original requests. The byte
// association gives the representative to read for each of those rows.
template <unsigned capacity>
struct Reconstruction {
  Columns<capacity> rows;
  uint8_t from[wave_limit];

  void finish(Command& op, index_type base, unsigned n) noexcept {
    op.deliver(rows.view(n), base, nullptr, from);
  }
};

// Discover groups within a single get binding, across no intervening edit.
struct ReadGroup : Reconstruction<wave_limit> {
  unsigned runs(Words input) noexcept {
    rows.codes[0] = input[0];
    from[0] = 0;
    unsigned n = 1;
    for (unsigned i = 1; i < input.size(); ++i) {
      rows.codes[n] = input[i];
      n += input[i] != input[i - 1];
      from[i] = uint8_t(n - 1);
    }
    return n;
  }

  unsigned dispersed(Words input) noexcept {
    // All tags can initially nominate row zero. An unequal code
    // replaces the nominee, so collisions can only lose savings.
    uint8_t tag[256]{};
    unsigned n = 1;
    rows.codes[0] = input[0];
    from[0] = 0;
    for (unsigned i = 1; i < input.size(); ++i) {
      auto& prior = tag[uint8_t(input[i])];
      bool same = rows.codes[prior] == input[i];
      rows.codes[n] = input[i];
      prior = from[i] = uint8_t(same ? prior : n);
      n += !same;
    }
    return n;
  }
};

class Repetition {
  enum class Use { none, runs, dispersed };
  Use use = Use::none;
  unsigned next = 1;
  bool alternate = false;

 public:
  size_t avoided = 0, observed = 0;
  bool eligible(unsigned n) noexcept { return n >= 48 && (use != Use::none || !--next); }
  unsigned select(ReadGroup& group, Words input) noexcept {
    if (use == Use::none) {
      ++observed;
      // Vary the gap to avoid always sampling the same phase.
      alternate = !alternate;
      next = alternate ? 41 : 61;
      unsigned adjacent = 0;
      for (unsigned i = 1; i < 32; ++i)
        adjacent += input[i] == input[i - 1];
      use = adjacent >= 16 ? Use::runs : Use::dispersed;
    }
    unsigned n = use == Use::runs ? group.runs(input) : group.dispersed(input);
    if (2 * n <= input.size())
      return n;
    use = Use::none;
    return 0;
  }
};

// Producer-only storage. Tickets replace original indices in a grouped
// box. A reply can release its box even if some representatives are
// still queued elsewhere. A separate session credit covers delivery.
class Replies {
  // Admission requires at least a halving of downstream work.
  static constexpr unsigned capacity = wave_limit / 2;
  struct Frame {
    Reconstruction<capacity> group;
    Command* op;
    index_type base;
    unsigned count, waiting;
    Frame* next;
  };
  unsigned limit;
  std::unique_ptr<Frame[]> frames;
  Frame* available = nullptr;
  Frame* ready = nullptr;

 public:
  explicit Replies(size_t budget) : limit(unsigned(std::min<size_t>(32, budget / sizeof(Frame)))) {}
  size_t bytes() const noexcept { return frames ? limit * sizeof(Frame) : 0; }
  bool reserve(Command& op, index_type index, unsigned total, const ReadGroup& in, unsigned n,
               size_t& ticket) noexcept {
    if (n > capacity)
      return false;
    if (!frames && limit) {
      frames.reset(new (std::nothrow) Frame[limit]);
      if (!frames)
        limit = 0;
      for (unsigned j = 0; j < limit; ++j) {
        frames[j].next = available;
        available = &frames[j];
      }
    }
    if (!available)
      return false;
    auto& f = *available;
    available = f.next;
    ticket = size_t(&f - frames.get()) * capacity;
    f.op = &op;
    f.base = index;
    f.count = total;
    f.waiting = n;
    std::copy_n(in.rows.codes, n, f.group.rows.codes);
    std::copy_n(in.from, total, f.group.from);
    ++op.session.outstanding;
    return true;
  }
  void accept(Wave w, const index_type* tickets) noexcept {
    for (unsigned i = 0; i < w.size; ++i) {
      auto& f = frames[tickets[i] / capacity];
      auto j = tickets[i] % capacity;
      assert(f.waiting && f.group.rows.codes[j] == w.codes[i]);
      f.group.rows.values[j] = w.values[i];
      f.group.rows.found[j] = w.found[i];
      if (!--f.waiting) {
        f.next = ready;
        ready = &f;
      }
    }
  }
  bool deliver() noexcept {
    if (!ready)
      return false;
    auto& f = *ready;
    ready = f.next;
    f.group.finish(*f.op, f.base, f.count);
    --f.op->session.outstanding;
    f.next = available;
    available = &f;
    return true;
  }
};
}  // namespace ikea::ht::detail
