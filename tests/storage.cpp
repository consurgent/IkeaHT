// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <bit>
#include <ikea/ht/detail/store.hpp>
#include <random>
#include <vector>

#include "check.hpp"

using namespace ikea::ht::detail;
void nesting() {
  std::mt19937_64 random(217);
  for (unsigned i = 0; i < 10000; ++i) {
    auto lo = random();
    auto hi = lo + std::min(~lo, random() & ones(random() % 65));
    auto f = Field::pack({lo, hi});
    while (f.bytes < 8) {
      auto next = wider(f);
      CHECK(next.bytes == 1 + f.bytes);
      CHECK(next.fits(f.base) && next.fits(f.base + f.mask));
      f = next;
    }
  }
}

// A field chosen from one wave has to hold a steady column to its end,
// rising or falling, and spend nothing on one that was shuffled.
void trends() {
  constexpr unsigned wave = 256;
  const Permutation mix(91);
  std::mt19937_64 random(5);
  for (unsigned workers : {1u, 3u})
    for (Word step : {Word(1), Word(1000), Word(1) << 30}) {
      const auto layout = Layout::reserve(300000, workers);
      const Word rows = Word(layout.groups()) * Layout::target / workers, first = Word(1) << 60;
      auto choose = [&](auto at) {
        std::vector<Word> codes, values;
        for (unsigned i = 0; i < wave; ++i) {
          values.push_back(at(i));
          codes.push_back(mix(values.back()));
        }
        return estimate(layout, mix, workers, codes, values, true);
      };
      auto holds = [&](const Packing& fmt, Word key) {
        return fmt.value.fits(key) && fmt.key.fits(mix(key) >> (layout.shift + Layout::fp_bits));
      };
      auto up = choose([&](Word i) { return first + i * step + random() % step; });
      auto down = choose([&](Word i) { return first - i * step - random() % step; });
      for (Word i : {Word(1), Word(wave), rows / 2, rows})
        CHECK(holds(up, first + i * step) && holds(down, first - i * step));
      auto drawn = [&](Word) { return first + random() % rows * step; };
      CHECK(up.value.bytes <= choose(drawn).value.bytes + 1);
      CHECK(choose(drawn).stride <= up.stride);
    }
  // A trend past either end of the domain stops there.
  std::vector<Word> x(wave);
  for (unsigned i = 0; i < wave; ++i)
    x[i] = Word(i) << 56;
  CHECK(trend(x, 1 << 20).hi == ~Word{});
  std::reverse(x.begin(), x.end());
  CHECK(trend(x, 1 << 20).lo == 0);
}

void suffix_bounds() {
  // Model an overestimate independently of the interleaving that
  // produced it. A packed key needs at most 64 - 10 - 14 bits.
  Layout src(1, false);
  for (;;) {
    auto limit = ~Word{} >> (src.shift + Layout::fp_bits);
    auto check = [&](Layout dst) {
      auto delta = dst.shift - src.shift;
      for (auto range : {Range{0, ~Word{}}, Range{0, limit}, Range{limit - 259, limit}}) {
        auto f = suffix_field(Field::pack(range), src, dst);
        CHECK(f.bytes <= 5 && f.fits(range.lo >> delta) && f.fits(limit >> delta));
      }
    };
    check(src);
    if (src.half() && src.regions == Layout::max_regions)
      break;
    check(src.next());
    src = src.next();
  }
}

void population() {
  Census values;
  Field f = Field::pack({0, 128});
  auto add = [&](Word x) { values.change(f, f.base, x); };
  auto drop = [&](Word x) { values.change(f, x, f.base); };
  add(~Word{});
  for (unsigned i = 0; i < 20000; ++i)
    values.change(f, ~Word(i), ~Word(i + 1));
  CHECK(values.outliers() == 1 && values.choose(f, 1024).bytes == 1);
  for (unsigned i = 0; i < 300; ++i)
    add(i + 300);
  CHECK(values.outliers() == 301 && values.choose(f, 1024).bytes == 2);
  for (unsigned i = 0; i < 300; ++i)
    drop(i + 300);
  drop(~Word(20000));
  CHECK(!values.outliers() && !values.proposed_width(256));
  // The first trigger can come from just one seven-byte value among
  // many eight-byte values. A second migration would follow at once.
  Census wide, gap;
  for (unsigned i = 0; i < 100; ++i) {
    wide.change(f, 0, ~Word(i));
    gap.change(f, 0, ~Word(i));
  }
  CHECK(wide.choose(f, 2400).bytes == 1);
  wide.change(f, 0, Word{1} << 48);
  gap.change(f, 0, 256);
  CHECK(!wide.proposed_width(2400) && !gap.proposed_width(2400));
  wide.change(f, 0, ~Word(100));
  for (unsigned i = 1; i < 100; ++i)
    gap.change(f, 0, 256 + i);
  CHECK(wide.choose(f, 2400).bytes == 8);
  CHECK(gap.choose(f, 2400).bytes == 2);
  Census offset;
  for (unsigned i = 0; i < 1024; ++i)
    offset.change(f, 0, (Word{7} << 56) + i % 128);
  auto selected = offset.choose(f, 1024, 1);
  CHECK(selected.bytes == 1 && selected.fits(Word{7} << 56));
}

void yard() {
  Overflow yard;
  Overflow::Work work;
  Word salt = 83;
  std::vector<Word> live;
  auto check_lanes = [&] {
    size_t rows = 0;
    for (size_t j = 0; j < yard.group_count(); ++j) {
      auto bits = yard.occupied(j);
      CHECK(bits < (1u << 15));
      for (; bits; bits &= bits - 1) {
        auto e = yard.entry(j, std::countr_zero(bits));
        CHECK(yard.find(e->code, salt).record == e.record);
        ++rows;
      }
    }
    CHECK(rows == live.size());
  };
  for (Word i = 0; i < 1760; ++i) {
    yard.insert({i, i + 7}, salt, work);
    live.push_back(i);
    if (i > 10 && i % 19 == 0) {
      auto& code = live[(i * 37) % live.size()];
      yard.erase(yard.find(code, salt));
      CHECK(!yard.find(code, salt));
      code = live.back();
      live.pop_back();
    }
    if (i % 113 == 6)
      work.step(salt);
    if (i % 32 == 0) {
      check_lanes();
      for (auto x : live) {
        auto e = yard.find(x, salt);
        CHECK(e && e->value == x + 7);
      }
    }
    CHECK(yard.size() == live.size());
  }
  CHECK(work.pending());
  auto bytes = yard.bytes();
  unsigned steps = 0;
  while (work.step(salt))
    ++steps;
  CHECK(steps > 1 && yard.bytes() < bytes);
  check_lanes();
  for (auto x : live)
    CHECK(yard.find(x, salt));
}

// Hand off a chain containing an unfinished rehash at either end
// and one that ordinary inserts already finished in the middle.
void handoff() {
  constexpr Word salt = 45;
  Overflow yards[3];
  Overflow::Work original, next[2];
  for (unsigned r = 0; r < 3; ++r)
    for (unsigned i = 0; i < (r == 1 ? 18u : 27u); ++i)
      yards[r].insert({i, r}, salt, original, r);
  for (auto& yard : yards)
    CHECK(yard.queued());
  original.transfer([&](unsigned r) -> Overflow::Work& { return next[r / 2]; });
  CHECK(!original.pending() && !yards[1].queued());
  for (unsigned i = 0; i < 2; ++i) {
    CHECK(yards[i * 2].queued() && next[i].pending());
    CHECK(next[i].step(salt) && !next[i].pending());
    CHECK(!yards[i * 2].queued());
  }
  for (unsigned r = 0; r < 3; ++r)
    for (Word i = 0; i < yards[r].size(); ++i) {
      auto entry = yards[r].find(i, salt);
      CHECK(entry && entry->value == r);
    }
}

void pages() {
  constexpr auto n = Pages<byte>::quantum * 8;
  Pages<byte> memory(n, true);
  CHECK(memory[0] == byte{0} && memory[n - 1] == byte{0});
  CHECK(!memory.prepare_write(1, n - 2));
  std::fill_n(memory.data(), n, byte{7});
  memory.prepare_write(n / 4, n / 2);
  CHECK(std::all_of(memory.data(), memory.data() + n, [](byte b) { return b == byte{7}; }));
  size_t cursor = 19;
  while (cursor < n - 400) {
    auto after = memory.discard(cursor, n - 400, true);
    CHECK(after > cursor && after <= n - 400);
    cursor = after;
  }
  CHECK(memory[18] == byte{7} && memory[n - 400] == byte{7});
  // The last page still holds live bytes. Come back for it later.
  auto paused = memory.discard(0, n - 400, false);
  CHECK(paused <= n - 400 && (!memory.mapped || paused % 4096 == 0));
  // Memory from the allocator keeps its bytes until it is freed.
  Pages<byte> small(n, false);
  std::fill_n(small.data(), n, byte{7});
  CHECK(!small.prepare_write(0, n) && small.discard(0, n, true) == n);
  CHECK(small[0] == byte{7} && small[n - 1] == byte{7});
}
int main() {
  nesting();
  trends();
  suffix_bounds();
  population();
  yard();
  handoff();
  pages();
}
