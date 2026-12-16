// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <utility>

#include "ctrl.hpp"

namespace ikea::ht::detail {
struct Record {
  Word code, value;
};

// Only the region owner can mutate these arrays. A vacant position
// terminates no search. A missing continuation bit does.
class Overflow {
  struct Tag {
    Word home;
    uint8_t tag, bit;
    explicit Tag(Word h) : home(h), tag(uint8_t(h >> 56)), bit(1u << ((h >> 48) & 7)) {
      if (!tag)
        tag = 1;
    }
  };
  std::unique_ptr<BackCtrl[]> ctrl;
  std::unique_ptr<Record[]> slots;
  size_t groups = 0, count = 0;

  void put(Record item, Tag t) noexcept {
    auto j = t.home & (groups - 1);
    while (true) {
      if (auto free = ctrl[j].equal(0)) {
        auto i = std::countr_zero(free);
        slots[15 * j + i] = item;
        ctrl[j].tags[i] = t.tag;
        ++count;
        return;
      }
      ctrl[j].continued |= t.bit;
      j = (j + 1) & (groups - 1);
    }
  }
  void expand(Word salt) {
    Overflow next;
    next.groups = groups ? groups * 2 : 1;
    next.ctrl = std::make_unique<BackCtrl[]>(next.groups);
    next.slots.reset(new Record[next.groups * 15]);
    for (size_t j = 0; j < groups; ++j) {
      for (unsigned m = ~ctrl[j].equal(0) & 0x7fff; m; m &= m - 1) {
        auto r = slots[15 * j + std::countr_zero(m)];
        next.put(r, Tag(scatter(r.code ^ salt)));
      }
    }
    *this = std::move(next);
  }

 public:
  size_t group_count() const { return groups; }
  unsigned occupied(size_t j) const { return ~ctrl[j].equal(0) & 0x7fff; }
  Record& at(size_t j, unsigned i) const { return slots[15 * j + i]; }
  size_t size() const { return count; }
  size_t bytes() const { return groups * (sizeof(BackCtrl) + 15 * sizeof(Record)); }
  Record* find(Word code, Word salt) const noexcept {
    Tag t(scatter(code ^ salt));
    for (size_t n = 0; n < groups; ++n) {
      auto j = (t.home + n) & (groups - 1);
      for (unsigned m = ctrl[j].equal(t.tag); m; m &= m - 1) {
        auto* p = &slots[15 * j + std::countr_zero(m)];
        if (p->code == code)
          return p;
      }
      if (!(ctrl[j].continued & t.bit))
        break;
    }
    return nullptr;
  }
  void erase(Record* p) {
    auto i = p - slots.get();
    ctrl[i / 15].tags[i % 15] = 0;
    --count;
  }
  void insert(Record r, Word salt) {
    if (count == 13 * groups)
      expand(salt);
    put(r, Tag(scatter(r.code ^ salt)));
  }
};
}  // namespace ikea::ht::detail
