// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cassert>
#include <limits>
#include <memory>
#include <new>
#include <utility>
#if defined(__SSE2__) || defined(_M_X64)
#include <immintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

#include "layout.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// A vacant position cannot terminate a search. A missing continuation
// bit proves this class never passed the group. Preserve those bits
// through deletion and partial rehash.
class Overflow {
  struct BackCtrl {
    uint8_t tags[15], continued;
    // Load the group as a whole. The continuation byte can equal
    // any tag, including zero, but never names a slot.
    unsigned equal(uint8_t tag) const {
#if defined(__SSE2__) || defined(_M_X64)
      auto x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(this));
      return unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_set1_epi8(char(tag))))) & 0x7fff;
#elif defined(__ARM_NEON)
      auto x = vld1q_u8(reinterpret_cast<const uint8_t*>(this));
      auto bits = vcreate_u8(0x8040201008040201ull);
      auto matches = vandq_u8(vceqq_u8(x, vdupq_n_u8(tag)), vcombine_u8(bits, bits));
      auto pairs = vpadd_u8(vget_low_u8(matches), vget_high_u8(matches));
      auto fours = vpadd_u8(pairs, pairs);
      return vget_lane_u16(vreinterpret_u16_u8(vpadd_u8(fours, fours)), 0) & 0x7fff;
#elif defined(__wasm_simd128__)
      auto x = wasm_v128_load(this);
      return wasm_i8x16_bitmask(wasm_i8x16_eq(x, wasm_i8x16_splat(tag))) & 0x7fff;
#else
      unsigned result = 0;
      for (unsigned i = 0; i < 15; ++i)
        result |= unsigned(tags[i] == tag) << i;
      return result;
#endif
    }
  };
  static_assert(sizeof(BackCtrl) == 16);

  struct Tag {
    Word home;
    uint8_t tag, bit;
    explicit Tag(Word h) : home(h), tag(uint8_t(h >> 56)), bit(1u << ((h >> 48) & 7)) {
      if (!tag)
        tag = 1;
    }
  };

 public:
  struct Entry {
    Record* record = nullptr;
    uint8_t* tag = nullptr;
    explicit operator bool() const noexcept { return record != nullptr; }
    Record* operator->() const noexcept { return record; }
  };

 private:
  struct Bank {
    std::unique_ptr<BackCtrl[]> ctrl;
    std::unique_ptr<Record[]> slots;
    size_t groups = 0;
    Bank() = default;
    explicit Bank(size_t n) : groups(n) {
      if (!n || n > std::numeric_limits<size_t>::max() / (15 * sizeof(Record)))
        throw std::bad_array_new_length();
      ctrl = std::make_unique<BackCtrl[]>(n);
      slots.reset(new Record[15 * n]);
    }
    unsigned occupied(size_t j) const { return ~ctrl[j].equal(0) & 0x7fff; }
    Entry at(size_t j, unsigned lane) const { return {&slots[j * 15 + lane], &ctrl[j].tags[lane]}; }
    Entry find(Word code, Tag t) const noexcept {
      for (size_t n = 0; n < groups; ++n) {
        auto j = (t.home + n) & (groups - 1);
        for (unsigned m = ctrl[j].equal(t.tag); m; m &= m - 1) {
          auto e = at(j, std::countr_zero(m));
          if (e->code == code)
            return e;
        }
        if (!(ctrl[j].continued & t.bit))
          break;
      }
      return {};
    }
    void put(Record item, Tag t) noexcept {
      auto j = t.home & (groups - 1);
      while (true) {
        if (auto free = ctrl[j].equal(0)) {
          auto e = at(j, std::countr_zero(free));
          *e.record = item;
          *e.tag = t.tag;
          return;
        }
        ctrl[j].continued |= t.bit;
        j = (j + 1) & (groups - 1);
      }
    }
  };
  Bank current, previous;
  size_t count = 0, cursor = 0;
  Overflow* link = nullptr;
  unsigned region = 0;

  void advance(Word salt) noexcept {
    auto j = cursor++;
    for (auto m = previous.occupied(j); m; m &= m - 1) {
      auto e = previous.at(j, std::countr_zero(m));
      current.put(*e.record, Tag(scatter(e->code ^ salt)));
      *e.tag = 0;
    }
    if (cursor == previous.groups)
      previous = {};
  }

 public:
  // Intrusive owner worklist. Each rehash is queued at most once.
  // An insertion can finish it first. The list still unlinks it.
  class Work {
    Overflow* first = nullptr;

    // A self-link marks the tail. Only an unlinked yard has a null link.
    Overflow& pop() noexcept {
      auto& y = *first;
      first = y.link == &y ? nullptr : y.link;
      y.link = nullptr;
      return y;
    }

   public:
    bool pending() const noexcept { return first != nullptr; }
    void enlist(Overflow& y) noexcept {
      if (!y.link && y.previous.groups) {
        y.link = first ? first : &y;
        first = &y;
      }
    }
    void transfer(auto destination) noexcept {
      while (first) {
        auto& y = pop();
        if (y.previous.groups)
          destination(y.region).enlist(y);
      }
    }
    bool step(Word salt, unsigned budget = 1) noexcept {
      if (!first)
        return false;
      while (first && budget--) {
        if (first->previous.groups)
          first->advance(salt);
        if (!first->previous.groups)
          pop();
      }
      return true;
    }
  };

  size_t size() const { return count; }
  bool queued() const { return link != nullptr; }
  size_t group_count() const { return current.groups + previous.groups; }
  size_t bytes() const { return group_count() * (sizeof(BackCtrl) + 15 * sizeof(Record)); }
  unsigned occupied(size_t j) const {
    return j < current.groups ? current.occupied(j) : previous.occupied(j - current.groups);
  }
  Entry entry(size_t j, unsigned lane) const {
    return j < current.groups ? current.at(j, lane) : previous.at(j - current.groups, lane);
  }
  Entry find(Word code, Word salt) const noexcept {
    Tag t(scatter(code ^ salt));
    auto e = current.find(code, t);
    return e ? e : previous.find(code, t);
  }
  void erase(Entry e) noexcept {
    *e.tag = 0;
    --count;
  }
  void insert(Record r, Word salt, Work& work, unsigned owner_region = 0) {
    if (count == 13 * current.groups) {
      // A doubling admits another 13 entries per old group. Helping
      // by one group on every insert finishes before the next doubling.
      assert(!previous.groups);
      Bank fresh(current.groups ? current.groups * 2 : 1);
      previous = std::move(current);
      current = std::move(fresh);
      cursor = 0;
      region = owner_region;
      work.enlist(*this);
    }
    if (previous.groups)
      advance(salt);
    current.put(r, Tag(scatter(r.code ^ salt)));
    ++count;
  }
};
}  // namespace ikea::ht::detail
