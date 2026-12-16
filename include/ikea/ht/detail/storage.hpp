// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <span>

#include "overflow.hpp"

namespace ikea::ht::detail {
using Words = std::span<const Word>;

struct Answer {
  Word value = 0;
  bool found = false;
};

// Only the initial field choice depends on the sample. Every subsequent
// request must be representable, including the excluded extremes.
inline Range sample(Words x) {
  Range outer, inner;
  for (auto v : x) {
    inner.lo = std::min(inner.lo, std::max(v, outer.lo));
    inner.hi = std::max(inner.hi, std::min(v, outer.hi));
    outer.add(v);
  }
  return x.size() >= 64 ? inner : outer;
}
inline Packing estimate(Layout layout, Words codes, Words values, bool map) {
  auto r = sample(codes);
  auto shift = layout.shift + Layout::fp_bits;
  Field suffix = Field::pack({r.lo >> shift, r.hi >> shift});
  return {suffix, Field::pack(sample(values), map ? 1 : 0)};
}

inline void prefetch(const void* p) {
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p);
#else
  (void)p;
#endif
}
inline void prefetch_write(const void* p) {
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p, 1);
#else
  (void)p;
#endif
}

struct Probe {
  Ctrl* ctrl;
  byte* slots;
  Word q;
  Word suffix() const { return q >> Layout::fp_bits; }
  byte* slot(unsigned i, const Packing& fmt) const { return slots + i * fmt.stride; }
  unsigned hits() const { return ctrl->matches(q); }
  bool maybe() const { return ctrl->maybe(q); }
};

struct Position {
  static constexpr unsigned absent = Layout::lanes;
  unsigned lane = absent;
  Record* back = nullptr;
  bool found() const { return lane != absent || back; }
};

// Each generation owns one pair of front arrays. Even a zero-stride
// range has a guard for wide reads. Padding keeps them within ownership.
class Generation {
  static constexpr size_t guard = 64;
  size_t slot_bytes() const {
    return layout.groups() * Layout::lanes * packing.stride + guard * layout.regions;
  }

 public:
  const Layout layout;
  const Packing packing;
  const Word salt;

 private:
  std::unique_ptr<Ctrl[]> ctrl;
  std::unique_ptr<byte[]> slots;
  std::unique_ptr<Overflow[]> backs;

 public:
  Generation(Layout g, Packing fmt, Word salt)
      : layout(g),
        packing(fmt),
        salt(salt),
        ctrl(std::make_unique<Ctrl[]>(layout.groups())),
        slots(std::make_unique<byte[]>(slot_bytes())),
        backs(std::make_unique<Overflow[]>(layout.regions)) {}
  size_t front_bytes() const {
    return layout.groups() * sizeof(Ctrl) + slot_bytes() + sizeof(Overflow) * layout.regions;
  }
  Overflow& overflow(Word code) const { return backs[layout.region(code)]; }
  const Overflow& at(unsigned region) const { return backs[region]; }

  unsigned occupied(unsigned bucket) const { return ~ctrl[bucket].vacant(); }
  Record decode(unsigned region, unsigned bucket, unsigned lane) const {
    auto fp = Ctrl::fp(ctrl[bucket].lanes[lane]);
    auto* slot =
        slots.get() + (size_t(bucket) * Layout::lanes + lane) * packing.stride + region * guard;
    return {layout.code(bucket, fp, packing.suffix(slot)), packing.read(slot)};
  }

  Probe probe(Word code) const {
    unsigned bucket = layout.bucket(code);
    auto offset = size_t(bucket) * Layout::lanes * packing.stride + layout.region(code) * guard;
    return {ctrl.get() + bucket, slots.get() + offset, code >> layout.shift};
  }

  // This is the only multi-candidate search. A false fingerprint
  // match cannot rule out another front slot or an overflow record.
  Position locate(Probe p, Word code, unsigned mask) const noexcept {
    while (mask) {
      auto i = unsigned(std::countr_zero(mask));
      if (packing.suffix(p.slot(i, packing)) == p.suffix())
        return {i};
      mask &= mask - 1;
    }
    if (p.maybe())
      return {Position::absent, overflow(code).find(code, salt)};
    return {};
  }
  Answer before(Probe p, Position pos) const {
    if (pos.back)
      return {pos.back->value, true};
    if (pos.lane != Position::absent)
      return {packing.read(p.slot(pos.lane, packing)), true};
    return {};
  }
  Answer lookup(Word code) const {
    auto p = probe(code);
    return before(p, locate(p, code, p.hits()));
  }

  void erase(Probe p, Word code, Position pos) {
    if (pos.back)
      overflow(code).erase(pos.back);
    else if (pos.found())
      p.ctrl->erase(pos.lane);
  }

  // Commit only after the last operation that can fail. The previous
  // location stays authoritative through any back-yard allocation.
  void write(Probe p, Word code, Position pos, Word value) {
    if (pos.back) {
      pos.back->value = value;
      return;
    }
    if (packing.key.fits(p.suffix()) && packing.value.fits(value)) {
      if (pos.found()) {
        packing.update(p.slot(pos.lane, packing), value);
        return;
      }
      if (auto free = p.ctrl->vacant()) {
        auto i = std::countr_zero(free);
        packing.write(p.slot(i, packing), p.suffix(), value);
        p.ctrl->publish(i, p.q);
        return;
      }
    }
    overflow(code).insert({code, value}, salt);
    p.ctrl->mark(p.q);
    if (pos.found())
      p.ctrl->erase(pos.lane);
  }
};
}  // namespace ikea::ht::detail
