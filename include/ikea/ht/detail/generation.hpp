// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <limits>
#include <memory>
#include <new>

#include "census.hpp"
#include "control.hpp"
#include "layout.hpp"
#include "overflow.hpp"
#include "packing.hpp"
#include "pages.hpp"
#include "transfer.hpp"
#include "unpack.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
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
  Overflow::Entry back{};
  bool found() const { return lane != absent || back; }
};

// Exactly the prefix has moved. Only a failed move can leave the next
// bucket open between turns. Page cursors may lag the record cursor.
struct Region {
  Overflow back;
  unsigned prefix = 0;
  bool open = false;
  uint16_t deletions = 0;
  size_t spill = 0;
  size_t returned_slots = 0, returned_ctrl = 0;
};

enum class Location { source, destination, crossing };

// Each generation owns one pair of front arrays. Even a zero-stride
// range has a guard for wide reads. Padding keeps them within ownership.
class Generation {
  static constexpr size_t guard = 64;
  size_t slot_bytes() const {
    Word n = Word(layout.groups()) * Layout::lanes * packing.stride + guard * layout.regions;
    if (n > std::numeric_limits<size_t>::max())
      throw std::bad_array_new_length();
    return size_t(n);
  }

 public:
  const Layout layout;
  const Packing packing;
  const Word salt;
  Census keys, values;
  std::atomic<size_t> population = 0;

 private:
  // Every owner updates the population. Keep it off the line with the
  // addresses that each of them needs on every wave.
  [[maybe_unused]] byte apart[64 - sizeof(population)];

 public:
  std::unique_ptr<Generation> source;

  // Apply net changes once per turn, including a committed prefix on
  // exceptional return. Unsigned subtraction represents a negative net.
  struct Change {
    Generation& generation;
    size_t net = 0;
    unsigned revisit = ~0u;

    // Each erased back record can leave one summary bit behind.
    // Nominate at most one range per wave, even on a burst of deletes.
    void erase(Probe p, Word code, Position pos) {
      generation.erase(p, code, pos);
      if (pos.back) {
        auto i = generation.layout.region(code);
        auto& n = generation.range(i).deletions;
        if (++n == 256) {
          n = 0;
          revisit = i;
        }
      }
    }

    ~Change() {
      if (net)
        generation.population.fetch_add(net, std::memory_order_relaxed);
    }
  };

 private:
  std::atomic<unsigned> releases = 0;
  Pages<Ctrl> ctrl;
  Pages<byte> slots;
  std::unique_ptr<Region[]> ranges;
  byte* address(unsigned i, unsigned b) const {
    return slots.data() + size_t(b) * Layout::lanes * packing.stride + i * guard;
  }

  bool insert_front(Probe p, Word value) const noexcept {
    auto free = p.ctrl->vacant();
    if (!free || !packing.key.fits(p.suffix()) || !packing.value.fits(value))
      return false;
    auto lane = std::countr_zero(free);
    packing.write(p.slot(lane, packing), p.suffix(), value);
    p.ctrl->publish(lane, p.q);
    return true;
  }

  unsigned split(unsigned region, unsigned bucket, Generation& dst) noexcept {
    auto& in = ctrl[bucket];
    auto live = ~in.vacant();
    if (!live)
      return 0;
    auto* p = address(region, bucket);
    auto send = [&](unsigned r, unsigned b, unsigned mask) {
      return mask ? append_packed(in, p, mask, dst.ctrl[b], dst.address(r, b), packing.stride) : 0u;
    };
    if (!layout.half()) {
      auto base = bucket + (bucket >> 1);
      auto upper = thirds(in, 2 - (bucket & 1));
      auto n = send(region, base, live & ~upper);
      return n + send(region, base + 1, live & upper);
    }
    // Reverse the 3:2 mapping first. The middle bucket contains
    // odd origins with residue zero and even origins with residue two.
    unsigned digit = bucket % 3, base = 2 * (bucket / 3);
    unsigned odd = digit == 1 ? ~thirds(in, 1) : digit == 2 ? ~0u : 0;
    unsigned upper = fp_bit(in, std::bit_width(layout.mask) - layout.shift);
    auto child = [&](unsigned r, unsigned b, unsigned m) {
      auto n = send(r, b, m & ~odd);
      return n + send(r, b + 1, m & odd);
    };
    auto n = child(region, base, live & ~upper);
    return n + child(region + layout.regions, base + layout.mask + 1, live & upper);
  }

 public:
  Generation(Layout g, Packing fmt, Word salt)
      : layout(g),
        packing(fmt),
        salt(salt),
        ctrl(layout.groups(), layout.regions > 1),
        slots(slot_bytes(), layout.regions > 1),
        ranges(std::make_unique<Region[]>(layout.regions)) {
    if (!ctrl.mapped)
      std::fill_n(ctrl.data(), layout.groups(), Ctrl{});
  }
  // Set before publication or at a drained handoff. Each owner owes
  // one release, even if every range it received has already moved.
  // The final count belongs to reclamation itself. Publishing zero
  // before reset would allow the next migration to overlap that work.
  void expect_owners(unsigned count) noexcept {
    assert(source);
    releases.store(count + 1, std::memory_order_relaxed);
  }
  bool migrating() const noexcept { return releases.load(std::memory_order_acquire) != 0; }
  void release_owner() noexcept {
    assert(source);
    if (releases.fetch_sub(1, std::memory_order_acq_rel) == 2) {
      source.reset();
      releases.store(0, std::memory_order_release);
    }
  }

  size_t front_bytes() const {
    return layout.groups() * sizeof(Ctrl) + slot_bytes() + sizeof(Region) * layout.regions;
  }
  bool prepare_ctrl(unsigned first, unsigned count) noexcept {
    size_t bytes = layout.buckets * sizeof(Ctrl);
    return ctrl.prepare_write(first * bytes, count * bytes);
  }
  Overflow& overflow(Word code) const { return ranges[layout.region(code)].back; }
  Region& range(unsigned region) const { return ranges[region]; }
  const Overflow& at(unsigned region) const { return ranges[region].back; }

  Location location(Word code) const {
    auto i = layout.region(code);
    auto& r = ranges[i];
    auto b = layout.bucket(code);
    auto offset = b - i * layout.buckets;
    // The address comparison can be unpredictable. Only an opened
    // bucket or a residual yard needs another test and only the
    // latter consults an old summary, before its page is retired.
    bool partial = r.open & (offset == r.prefix);
    bool residual = bool(r.back.size()) & (offset < r.prefix);
    if ((partial | residual) && (partial || ctrl[b].maybe(code >> layout.shift))) [[unlikely]]
      return Location::crossing;
    return offset >= r.prefix ? Location::source : Location::destination;
  }

  bool retired(unsigned i) const {
    return ranges[i].returned_ctrl == layout.buckets * sizeof(Ctrl);
  }
  void move(unsigned i, Generation& dst, Overflow::Work& work, int budget);

  unsigned occupied(unsigned bucket) const { return ~ctrl[bucket].vacant(); }
  Decoder decoder(unsigned region, unsigned bucket) const {
    return {ctrl[bucket], address(region, bucket), packing, layout.origin(bucket)};
  }

  Probe probe(Word code) const {
    unsigned bucket = layout.bucket(code);
    return {ctrl.data() + bucket, address(layout.region(code), bucket), code >> layout.shift};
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
    if (pos.back) {
      keys.change(packing.key, p.suffix(), packing.key.base);
      values.change(packing.value, pos.back->value, packing.value.base);
      overflow(code).erase(pos.back);
    } else if (pos.found())
      p.ctrl->erase(pos.lane);
  }

  // Only the owner can observe this range. Between settled waves we
  // can clear the summaries, backfill vacancies and mark the remaining
  // records in both banks. No allocation, callback or yield in between.
  // Oversized yards wait for ordinary migration to rebuild their bits.
  [[gnu::noinline]] void refresh(unsigned i) noexcept {
    auto& yard = ranges[i].back;
    if (yard.group_count() > 256)
      return;
    auto* first = ctrl.data() + size_t(i) * layout.buckets;
    for (unsigned j = 0; j < layout.buckets; ++j)
      for (auto& lane : first[j].lanes)
        lane &= ~Ctrl::summary;
    for (size_t j = 0; j < yard.group_count(); ++j)
      for (auto m = yard.occupied(j); m; m &= m - 1) {
        auto e = yard.entry(j, std::countr_zero(m));
        auto p = probe(e->code);
        if (insert_front(p, e->value))
          yard.erase(e);
        else
          p.ctrl->mark(p.q);
      }
  }

  // A back record holds any value, so replacing one cannot fail.
  void amend(Record& back, Word value) noexcept {
    // An aligned field and every wider interval contain whole
    // field-sized blocks. A hot counter inside one block cannot
    // change its census bin. The extremes only guide future packing.
    auto f = packing.value;
    if ((f.base & f.mask) || (back.value ^ value) > f.mask)
      values.change(f, back.value, value);
    back.value = value;
  }

  // Commit only after the last operation that can fail. The previous
  // location stays authoritative through any back-yard allocation.
  void write(const Probe& p, Word code, const Position& pos, Word value, Overflow::Work& work) {
    if (pos.found()) {
      if (packing.value.fits(value)) {
        packing.update(p.slot(pos.lane, packing), value);
        return;
      }
    } else if (insert_front(p, value))
      return;
    overflow(code).insert({code, value}, salt, work, layout.region(code));
    keys.change(packing.key, packing.key.base, p.suffix());
    values.change(packing.value, packing.value.base, value);
    p.ctrl->mark(p.q);
    if (pos.found())
      p.ctrl->erase(pos.lane);
  }
};

// Assistance runs strictly between executor turns. Clear a source lane
// only after publishing its exact destination. A failed insert leaves
// that lane live and all earlier lanes absent, which is the retry log.
//
// The budget counts records. An empty bucket costs one, so a generation
// repacked early moves in a few waves, however large its reservation.
inline void Generation::move(unsigned i, Generation& dst, Overflow::Work& work, int budget) {
  auto& r = ranges[i];
  const unsigned n = layout.buckets;
  const unsigned first = i * n;
#if defined(__linux__)
  // A read of untouched ctrl can map Linux's shared zero page. The first
  // store then has to invalidate it on other cores. Write first instead.
  // Only this source range feeds these children. Until its first bucket
  // opens, all edits still go to the source. A failed transfer can leave
  // a live destination lane with prefix zero and the first bucket open.
  if (!r.prefix && !r.open) {
    for (unsigned child = i; child < dst.layout.regions; child += layout.regions) {
      auto* begin = dst.ctrl.data() + size_t(child) * dst.layout.buckets;
      // The stride is a hint. Larger pages get a few redundant stores.
      for (unsigned j = 0; j < dst.layout.buckets; j += 4096 / sizeof(Ctrl))
        begin[j].lanes[0] = 0;
    }
  }
#endif
  Change removed{*this}, added{dst};
  auto transfer = [&](Record x) {
    dst.write(dst.probe(x.code), x.code, {}, x.value, work);
    --removed.net;
    ++added.net;
  };
  bool compatible = layout.half() != dst.layout.half() && layout.shift == dst.layout.shift &&
                    packing == dst.packing;
  while (r.prefix < n && budget > 0) {
    unsigned b = first + r.prefix;
    budget -= 1 + std::popcount(occupied(b));
    r.open = true;
    if (compatible) {
      auto moved = split(i, b, dst);
      removed.net -= moved;
      added.net += moved;
    }
    auto rows = decoder(i, b);
    for (unsigned m = occupied(b); m; m &= m - 1) {
      auto lane = std::countr_zero(m);
      transfer(rows.at(lane));
      ctrl[b].erase(lane);
    }
    ++r.prefix;
    r.open = false;
  }
  size_t stride = Layout::lanes * packing.stride;
  size_t base = size_t(first) * stride + i * guard;
  size_t end = base + r.prefix * stride + (r.prefix == n ? guard : 0);
  r.returned_slots = slots.discard(base + r.returned_slots, end, r.prefix == n) - base;
  if (r.prefix < n || r.back.queued())
    return;

  // New writes now all target the destination. The source yard has
  // stable indices and can only lose records. Releases need no back
  // lookup once its last live tag has been removed.
  while (r.spill < r.back.group_count() && budget > 0) {
    for (auto m = r.back.occupied(r.spill); m; m &= m - 1) {
      auto e = r.back.entry(r.spill, std::countr_zero(m));
      auto x = *e.record;
      transfer(x);
      erase(probe(x.code), x.code, {Position::absent, e});
    }
    ++r.spill;
    budget -= Layout::target;
  }
  if (r.back.size() || base + r.returned_slots < end)
    return;
  r.back = {};
  auto ctrl_base = size_t(first) * sizeof(Ctrl);
  r.returned_ctrl =
      ctrl.discard(ctrl_base + r.returned_ctrl, ctrl_base + n * sizeof(Ctrl), true) - ctrl_base;
}
}  // namespace ikea::ht::detail
