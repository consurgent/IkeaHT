// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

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
  CHECK(values.exceptions() == 1 && values.choose(f, 1024).bytes == 1);
  for (unsigned i = 0; i < 300; ++i)
    add(i + 300);
  CHECK(values.exceptions() == 301 && values.choose(f, 1024).bytes == 2);
  for (unsigned i = 0; i < 300; ++i)
    drop(i + 300);
  drop(~Word(20000));
  CHECK(!values.exceptions() && !values.crowded(256));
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
    if (i % 32 == 0)
      for (auto x : live) {
        auto e = yard.find(x, salt);
        CHECK(e && e->value == x + 7);
      }
    CHECK(yard.size() == live.size());
  }
  CHECK(work.first);
  auto bytes = yard.bytes();
  unsigned steps = 0;
  while (work.step(salt))
    ++steps;
  CHECK(steps > 1 && yard.bytes() < bytes);
  for (auto x : live)
    CHECK(yard.find(x, salt));
}

void pages() {
  constexpr auto n = Pages<byte>::quantum * 8;
  Pages<byte> memory(n);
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
}
int main() {
  nesting();
  suffix_bounds();
  population();
  yard();
  pages();
}
