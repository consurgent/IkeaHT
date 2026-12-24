// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// The packed and vectorized parts of the implementation, each against the
// plain loop or ordinary container that defines it. Build this for every
// instruction set that selects different code.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <ikea/ht/detail/reduction.hpp>
#include <ikea/ht/detail/store.hpp>
#include <random>
#include <unordered_map>
#include <vector>

#include "check.hpp"

using namespace ikea::ht::detail;
// Include the zero and full masks that the compiler intrinsics leave undefined.
static_assert(countr_zero(0u) == 32 && countr_zero(Word{}) == 64);
static_assert(countr_one(~0u) == 32 && countr_one(~Word{}) == 64);
static_assert(bit_width(Word{}) == 0 && bit_width(~Word{}) == 64);
static_assert(bit_floor(0u) == 0 && bit_ceil(0u) == 1 && bit_ceil(3u) == 4);
static_assert(!has_single_bit(0u) && has_single_bit(Word{1} << 63));
static_assert(popcount(~Word{}) == 64);

std::mt19937_64 random_bits(1);
Word draw(Word n = 0) {
  return n ? random_bits() % n : random_bits();
}
// Every width is as likely as any other.
Word any_width() {
  return draw() & ones(unsigned(draw(65)));
}
Field field(unsigned bytes) {
  auto mask = ones(8 * bytes);
  return {draw() & ~mask, mask, bytes};
}

// Compare each mask operation with a loop independent of the compiler
// intrinsics, including empty masks, full runs and isolated high bits.
template <class T>
void bit_masks(T x) {
  constexpr int digits = sizeof(T) * 8;
  int width = 0, zeros = digits, count = 0;
  T floor = 0;
  for (int i = 0; i < digits; ++i)
    if (x & (T(1) << i)) {
      width = i + 1;
      zeros = std::min(zeros, i);
      floor = T(1) << i;
      ++count;
    }
  // Earlier C++20 libraries returned the unsigned input type from bit_width.
  CHECK(int(bit_width(x)) == width && bit_floor(x) == floor);
  CHECK(countr_zero(x) == zeros && countr_one(T(~x)) == zeros);
  CHECK(popcount(x) == count && has_single_bit(x) == (count == 1));
  if (width < digits || count == 1)
    CHECK(bit_ceil(x) == (count == 1 ? x : T(1) << width));
}
void bits_and_runs() {
  for (unsigned n = 0; n <= 64; ++n) {
    for (Word x : {ones(n), ~ones(n), ones(n) & ~ones(n / 2), any_width()}) {
      bit_masks(x);
      bit_masks(unsigned(x));
      bit_masks(uint16_t(x));
    }
  }
}

// A key and its code determine each other, and so do a code and its place.
void addresses() {
  for (unsigned i = 0; i < 100000; ++i) {
    static Permutation mix(draw());
    if (i % 1000 == 0)
      mix = Permutation(draw());
    auto x = any_width();
    CHECK(mix.key(mix(x)) == x && mix(mix.key(x)) == x);
    CHECK(int(bit_width(mix(x))) <= std::max(24, int(bit_width(x))));
  }
  for (Layout g(1, false);; g = g.next()) {
    const int bits = int(bit_width(g.mask));
    CHECK(int(g.shift) <= bits && bits <= int(g.shift) + 3);
    const bool last = g.half() && g.regions == Layout::max_regions;
    for (unsigned i = 0; i < 5000; ++i) {
      auto x = draw(), q = x >> g.shift;
      auto b = g.bucket(x);
      CHECK(b / g.buckets == g.region(x));
      CHECK(g.origin(b).code(Ctrl::fp(q), q >> Layout::fp_bits) == x);
      // Growth sends a region only to its own children.
      CHECK(last || (g.next().region(x) & (g.regions - 1)) == g.region(x));
    }
    if (last)
      break;
    // Packed records move unchanged until the overlap would be too wide.
    CHECK(g.next().shift == g.shift || int(bit_width(g.next().mask)) > int(g.shift) + 3);
  }
}

// Bit i of every mask is about lane i, and the summary bits are separate.
void masks() {
  for (unsigned round = 0; round < 20000; ++round) {
    Ctrl c;
    const Word q = draw();
    const unsigned rare = 1u << draw(5);
    for (auto& lane : c.lanes)
      lane = uint16_t(draw(rare) ? draw() : draw() & Ctrl::summary) ^ uint16_t(draw(2) << 14);
    for (unsigned n = unsigned(draw(3)); n; --n)
      c.publish(unsigned(draw(32)), q);
    const auto before = c;
    unsigned hits = 0, vacant = 0, upper[3]{}, bit = unsigned(draw(14)), ones = 0;
    for (unsigned i = 0; i < 32; ++i) {
      const unsigned x = c.lanes[i], fp = x & (Ctrl::live - 1), live = x >> 14 & 1;
      hits |= (live && fp == Ctrl::fp(q)) << i;
      vacant |= !live << i;
      upper[1] |= (fp % 3 >= 1) << i;
      upper[2] |= (fp % 3 >= 2) << i;
      ones |= (fp >> bit & 1) << i;
      CHECK(c.matches(i, q) == (hits >> i & 1) && c.occupied(i) == bool(live));
    }
    CHECK(c.matches(q) == hits && c.vacant() == vacant);
    CHECK(thirds(c, 1) == upper[1] && thirds(c, 2) == upper[2] && fp_bit(c, bit) == ones);
    const unsigned lane = c.preferred(q);
    CHECK((lane < 32) == bool(hits));
    CHECK(lane % 32 == countr_zero(hits ? hits : vacant ? vacant : 1u) % 32u);
    const auto n = unsigned(draw(33));
    if (n <= unsigned(popcount(hits | vacant))) {
      auto first = first_lanes(hits | vacant, n), rest = (hits | vacant) ^ first;
      CHECK(!(first & ~(hits | vacant)) && popcount(first) == int(n));
      CHECK(!rest || !first || int(bit_width(first)) <= countr_zero(rest));
    }
    c.mark(q);
    CHECK(c.maybe(q) && c.matches(q) == hits && c.vacant() == vacant);
    c.erase(5);
    c.publish(5, q);
    CHECK(c.maybe(q) && c.matches(5, q));
    c.lanes[5] = before.lanes[5];
    c.lanes[Ctrl::bit(q)] ^= (c.lanes[Ctrl::bit(q)] ^ before.lanes[Ctrl::bit(q)]) & Ctrl::summary;
    CHECK(!std::memcmp(&c, &before, sizeof(c)));
  }
}

// For every pair of field widths, slots hold their record and touch
// nothing else. Moving or decoding a chosen set of lanes keeps the order.
void slots() {
  for (unsigned round = 0; round < 54 * 200; ++round) {
    const Packing fmt(field(round % 6), field(round / 6 % 9));
    const unsigned stride = fmt.stride;
    const byte fence{0xbd};
    std::vector<byte> from(1 + 32 * stride + 64, fence), to(1 + 32 * stride + 1, fence);
    const Layout g(1u << draw(15), draw(2));
    const unsigned bucket = unsigned(draw(3)) + 300;
    Ctrl in{}, out{};
    std::array<Record, 32> rows;
    for (unsigned i = 0; i < 32; ++i) {
      auto suffix = fmt.key.base + (draw() & fmt.key.mask);
      auto value = fmt.value.base + (draw() & fmt.value.mask);
      auto slot = from.data() + 1 + i * stride;
      if (draw(2))
        fmt.write(slot, suffix, value);
      else {
        fmt.write(slot, suffix, fmt.value.base);
        fmt.update(slot, value);
      }
      in.lanes[i] = uint16_t(draw()) | Ctrl::live;
      rows[i] = {g.origin(bucket).code(Ctrl::fp(in.lanes[i]), suffix), value};
    }
    CHECK(from.front() == fence);
    CHECK(std::all_of(from.end() - 64, from.end(), [&](byte b) { return b == fence; }));

    const unsigned mask = draw(4) ? unsigned(draw()) : ~0u, n = unsigned(popcount(mask));
    const unsigned take = unsigned(draw(n + 1));
    std::array<Word, 33> codes{}, values{};
    codes[take] = values[take] = 123;
    const Decoder decoder{in, from.data() + 1, fmt, g.origin(bucket)};
    decoder.unpack(first_lanes(mask, take), codes.data(), values.data());
    CHECK(codes[take] == 123 && values[take] == 123);
    for (unsigned i = 0, m = mask; i < take; ++i, m &= m - 1) {
      auto& row = rows[countr_zero(m)];
      auto one = decoder.at(countr_zero(m));
      CHECK(codes[i] == row.code && values[i] == row.value);
      CHECK(one.code == row.code && one.value == row.value);
    }

    // Append after the last occupied lane, leaving what does not fit.
    const unsigned start = unsigned(draw(33));
    for (auto& lane : out.lanes)
      lane = uint16_t(draw(2) << 15);
    if (start)
      out.publish(start - 1, draw());
    Ctrl left = in, joined = out;
    auto expected = to;
    unsigned moved = 0;
    for (unsigned m = mask; m && start + moved < 32; m &= m - 1, ++moved) {
      unsigned lane = unsigned(countr_zero(m));
      joined.publish(start + moved, left.lanes[lane]);
      left.erase(lane);
      std::copy_n(from.data() + 1 + lane * stride, stride,
                  expected.data() + 1 + (start + moved) * stride);
    }
    CHECK(append_packed(in, from.data() + 1, mask, out, to.data() + 1, stride) == moved);
    CHECK(to == expected && !std::memcmp(&in, &left, 64) && !std::memcmp(&out, &joined, 64));
  }
}

// A field always covers what it was chosen for, and never wastes much.
void fields() {
  for (unsigned i = 0; i < 20000; ++i) {
    auto lo = draw(), hi = lo + std::min(~lo, any_width());
    auto f = Field::pack({lo, hi});
    CHECK(f.fits(lo) && f.fits(hi));
    for (Field next; f.bytes < 8; f = next) {
      next = wider(f);
      CHECK(next.bytes == f.bytes + 1 && next.fits(f.base) && next.fits(f.base + f.mask));
    }
  }
  // A suffix never repeats bits that the address already holds.
  for (Layout g(1, false); g.regions < Layout::max_regions; g = g.next())
    for (auto to : {g, g.next()}) {
      auto limit = ~Word{} >> (g.shift + Layout::fp_bits);
      auto lo = draw(limit);
      auto delta = to.shift - g.shift;
      auto f = suffix_field(Field::pack({lo, ~Word{}}), g, to);
      CHECK(f.bytes <= 5 && f.fits(lo >> delta) && f.fits(limit >> delta));
    }
  // One wave of a steady column predicts the rest. A shuffled wave of the
  // same column needs no more room than its range.
  for (unsigned round = 0; round < 200; ++round) {
    const unsigned workers = 1 + round % 3;
    const auto layout = Layout::reserve(300000, workers);
    const Permutation mix(draw());
    const Word rows = Word(layout.groups()) * Layout::target / workers;
    const Word step = Word(1) << draw(31), first = Word(1) << 60;
    const bool up = draw(2);
    auto at = [&](Word i) { return up ? first + i * step : first - i * step; };
    std::vector<Word> steady, shuffled, codes;
    for (unsigned i = 0; i < wave_limit; ++i) {
      steady.push_back(up ? at(i) + draw(step) : at(i) - draw(step));
      shuffled.push_back(at(draw(rows)));
    }
    auto choose = [&](const std::vector<Word>& column) {
      codes.clear();
      for (auto x : column)
        codes.push_back(mix(x));
      return estimate(layout, mix, workers, codes, column, true);
    };
    auto fmt = choose(steady), loose = choose(shuffled);
    for (Word i : {Word(1), Word(wave_limit), rows / 2, rows})
      CHECK(fmt.value.fits(at(i)) && fmt.key.fits(mix(at(i)) >> (layout.shift + Layout::fp_bits)));
    CHECK(fmt.value.bytes <= loose.value.bytes + 1 && loose.stride <= fmt.stride);
  }
  // Extrapolation stops at either end of the domain.
  std::vector<Word> x(wave_limit);
  for (unsigned i = 0; i < wave_limit; ++i)
    x[i] = Word(i) << 56;
  CHECK(trend(x, 1 << 20).hi == ~Word{});
  std::reverse(x.begin(), x.end());
  CHECK(trend(x, 1 << 20).lo == 0);

  // The census proposes a width exactly when a repack leaves few enough
  // exceptions behind and absorbs enough of them to be worth its cost.
  for (unsigned round = 0; round < 3000; ++round) {
    const auto f = field(1);
    Census census;
    std::vector<Word> live;
    const unsigned widths[] = {2 + unsigned(draw(7)), 2 + unsigned(draw(7))};
    for (auto n = draw(600); n; --n) {
      auto x = f.base ^ (draw() & ones(8 * widths[draw(8) == 0]));
      census.change(f, f.base, x);
      live.push_back(x);
      if (draw(3) == 0) {
        auto& old = live[draw(live.size())];
        census.change(f, old, f.base);
        old = live.back();
        live.pop_back();
      }
    }
    std::array<size_t, 9> covered{};
    for (auto x : live) {
      auto wide = f;
      while (!wide.fits(x))
        wide = wider(wide);
      for (unsigned i = wide.bytes; wide.bytes > 1 && i < 9; ++i)
        ++covered[i];
    }
    const size_t entries = live.size() + draw(20000), budget = std::max<size_t>(64, entries / 24);
    unsigned expected = 2;
    while (expected < 8 && covered[8] - covered[expected] > budget)
      ++expected;
    if (covered[8] <= budget || covered[expected] < budget)
      expected = 0;
    CHECK(census.outliers() == covered[8] && census.proposed_width(entries) == expected);
    auto chosen = census.choose(f, entries);
    CHECK(expected ? chosen.bytes <= expected : chosen.base == f.base && chosen.bytes == 1);
  }
}

// The back yard is a map. Its rehashes finish in small steps, on whichever
// owner holds them, and lose nothing.
void back_yard() {
  constexpr Word salt = 83;
  Overflow yards[3];
  std::unordered_map<Word, Word> truth[3];
  Overflow::Work work, owners[2];
  for (unsigned i = 0; i < 20000; ++i) {
    const unsigned r = unsigned(draw(3));
    auto& yard = yards[r];
    const Word code = draw(1 + i / 8);
    auto e = yard.find(code, salt);
    auto p = truth[r].find(code);
    CHECK(bool(e) == (p != truth[r].end()) && (!e || e->value == p->second));
    if (!e) {
      yard.insert({code, i}, salt, work, r);
      truth[r][code] = i;
    } else if (draw(3) == 0) {
      yard.erase(e);
      truth[r].erase(p);
    }
    CHECK(yard.size() == truth[r].size() && work.pending() >= yard.queued());
    if (i % 100 == 0)
      work.step(salt, unsigned(draw(4)));
    if (i % 1000 == 999) {
      work.transfer([&](unsigned region) -> Overflow::Work& { return owners[region / 2]; });
      CHECK(!work.pending() && owners[1].pending() == yards[2].queued());
      CHECK(owners[0].pending() == (yards[0].queued() || yards[1].queued()));
      const auto bytes = yard.bytes();
      const bool shrinks = yard.queued();
      while (owners[0].step(salt) || owners[1].step(salt)) {}
      CHECK(!yard.queued() && (yard.bytes() < bytes) == shrinks);
      for (unsigned s = 0; s < 3; ++s) {
        size_t rows = 0;
        for (size_t j = 0; j < yards[s].group_count(); ++j)
          for (auto m = yards[s].occupied(j); m; m &= m - 1, ++rows)
            CHECK(truth[s].at(yards[s].entry(j, countr_zero(m))->code) ==
                  yards[s].entry(j, countr_zero(m))->value);
        CHECK(rows == truth[s].size());
      }
    }
  }
}

// Releasing memory never touches a byte outside the range.
void pages() {
  constexpr auto n = Pages<byte>::quantum * 8;
  for (bool mapped : {true, false})
    for (unsigned round = 0; round < 50; ++round) {
      Pages<byte> memory(n, mapped);
      CHECK(!memory.mapped || (memory[0] == byte{0} && memory[n - 1] == byte{0}));
      std::fill_n(memory.data(), n, byte{7});
      memory.prepare_write(draw(8) * 4096, 4096 * draw(8));
      const size_t begin = draw(n / 2), end = begin + draw(n / 2);
      size_t cursor = begin;
      for (unsigned step = 0; step < 4; ++step) {
        auto after = memory.discard(cursor, cursor + draw(end - cursor + 1), false);
        CHECK(after >= cursor && after <= end);
        cursor = after;
      }
      CHECK(memory.discard(cursor, end, true) == end);
      auto kept = [](byte b) { return b == byte{7}; };
      CHECK(std::all_of(memory.data(), memory.data() + begin, kept));
      CHECK(std::all_of(memory.data() + end, memory.data() + n, kept));
#if defined(__linux__)
      // Elsewhere the system may keep a released page until it needs one.
      if (memory.mapped && end - begin > 3 * 4096 * 16)
        CHECK(std::any_of(memory.data() + begin, memory.data() + end, std::not_fn(kept)));
#endif
    }
}

// Merging repeated reads points each request at a row with its own code.
void groups() {
  for (unsigned round = 0; round < 20000; ++round) {
    ReadGroup g;
    const unsigned n = 1 + unsigned(draw(wave_limit)), distinct = 1 + unsigned(draw(n));
    std::vector<Word> in;
    unsigned runs = 1;
    for (unsigned i = 0; i < n; ++i) {
      in.push_back(round % 2 ? i / distinct : draw(distinct) << draw(2) * 44);
      runs += i && in[i] != in[i - 1];
    }
    const bool sorted = draw(2);
    const auto kept = sorted ? g.runs(in) : g.dispersed(in);
    CHECK(kept <= n && (!sorted || kept == runs));
    for (unsigned i = 0; i < n; ++i)
      CHECK(g.from[i] < kept && g.rows.codes[g.from[i]] == in[i]);
  }
}

int main() {
  bits_and_runs();
  addresses();
  masks();
  slots();
  fields();
  back_yard();
  pages();
  groups();
}
