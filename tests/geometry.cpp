// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <ikea/ht/detail/control.hpp>
#include <ikea/ht/detail/execute.hpp>
#include <ikea/ht/detail/generation.hpp>
#include <ikea/ht/detail/layout.hpp>
#include <ikea/ht/detail/overflow.hpp>
#include <ikea/ht/detail/packing.hpp>
#include <ikea/ht/detail/wave.hpp>
#include <ikea/ht/detail/word.hpp>
#include <iostream>
#include <random>

#include "check.hpp"

using namespace ikea::ht::detail;

void inverse() {
  std::mt19937_64 random(1281);
  for (unsigned i = 0; i < 32; ++i) {
    Permutation mix(random());
    for (unsigned j = 0; j < 8000; ++j) {
      auto x = random() & ones(random() % 65);
      CHECK(mix.key(mix(x)) == x);
      CHECK(mix(mix.key(x)) == x);
      CHECK(unsigned(std::bit_width(mix(x))) <= std::max(24u, unsigned(std::bit_width(x))));
    }
  }
  for (unsigned r = 1; r <= Layout::max_regions; r *= 2) {
    for (bool half : {false, true}) {
      Layout g(r, half);
      for (unsigned j = 0; j < 40000; ++j) {
        auto x = random();
        auto b = g.bucket(x);
        auto q = x >> g.shift;
        CHECK(b / g.buckets == g.region(x));
        CHECK(g.origin(b).code(Ctrl::fp(q), q >> Layout::fp_bits) == x);
        if (!half || r != Layout::max_regions)
          CHECK((g.next().region(x) & (r - 1)) == g.region(x));
      }
    }
  }
}

void packing() {
  std::mt19937_64 random(3021);
  for (unsigned k = 0; k <= 5; ++k)
    for (unsigned v = 0; v <= 8; ++v) {
      auto field = [&](unsigned n) {
        auto mask = ones(n * 8);
        return Field{random() & ~mask, mask, n};
      };
      Packing fmt(field(k), field(v));
      for (unsigned offset = 1; offset <= 16; ++offset) {
        std::array<byte, 48> storage;
        storage.fill(byte{0xba});
        auto slot = storage.data() + offset;
        auto code = fmt.key.base + (random() & fmt.key.mask);
        auto value = fmt.value.base + (random() & fmt.value.mask);
        fmt.write(slot, code, value);
        CHECK(fmt.suffix(slot) == code && fmt.read(slot) == value);
        for (unsigned j = 0; j < storage.size(); ++j)
          if (j < offset || j >= offset + fmt.stride)
            CHECK(storage[j] == byte{0xba});
      }
    }
}

// Every mask bit denotes the same lane on all instruction sets. A
// summary bit is independent of both membership and the fingerprint.
void lane_masks() {
  std::mt19937_64 random(1427);
  for (unsigned round = 0; round < 8192; ++round) {
    Ctrl c{};
    Word q = random();
    unsigned live = unsigned(random()), hits = live & unsigned(random());
    if (round < 32)
      live = hits = 1u << round;
    else if (round < 64) {
      live = ~(1u << (round - 32));
      hits = 0;
    } else if (round % 3 == 0) {
      if (round % 6 == 0)
        live = ~0u;
      hits = 0;
    }
    for (unsigned i = 0; i < 32; ++i) {
      auto bit = 1u << i;
      c.lanes[i] = uint16_t(random() & ~Ctrl::live);
      if (live & bit)
        c.publish(i, hits & bit ? q : q ^ 1);
    }
    auto expected = [&] {
      for (unsigned i = 0; i < 32; ++i)
        if (hits & (1u << i))
          return i;
      for (unsigned i = 0; i < 32; ++i)
        if (!(live & (1u << i)))
          return i + 32;
      return 32u;
    };
    auto lane = c.preferred(q);
    CHECK(lane % 32 == expected() % 32 && (lane < 32) == (hits != 0));
    CHECK(c.matches(q) == hits && c.vacant() == ~live);
    for (unsigned i = 0; i < 32; ++i) {
      CHECK(c.occupied(i) == bool(live & (1u << i)));
      CHECK(c.matches(i, q) == bool(hits & (1u << i)));
    }
  }
}

void collision() {
  for (bool half : {false, true}) {
    Layout layout(4, half);
    auto field = Field::pack({0, 127});
    Overflow::Work work;
    Generation g(layout, {field, field}, 7);
    // All share a fingerprint and a bucket. More than one ctrl group
    // of records exceeds the field width as well.
    auto code = [&](unsigned i) { return (Word(i) << (layout.shift + 14)) | layout.mask; };
    auto set = [&](unsigned i) {
      auto x = code(i);
      auto p = g.probe(x);
      g.write(p, x, g.locate(p, x, p.hits()), i, work);
    };
    for (unsigned i = 0; i < 512; ++i)
      set(i);
    CHECK(g.at(3).size() == 480);
    for (unsigned i = 0; i < 512; ++i) {
      auto x = code(i);
      auto p = g.probe(x);
      if (i % 3 == 0)
        g.erase(p, x, g.locate(p, x, p.hits()));
    }
    for (unsigned i = 0; i < 512; ++i) {
      auto a = g.lookup(code(i));
      CHECK(a.found == (i % 3 != 0));
      if (a.found)
        CHECK(a.value == i);
    }
    CHECK(!g.lookup(code(600)).found);
  }
}

// Leave two overflow banks active during the repair. All the ordinary
// records collide. A value outlier must stay marked even when a front
// vacancy opens up. Its bit shares the ctrl line with the stale mark.
void backfill() {
  for (bool half : {false, true}) {
    Layout layout(2, half);
    auto field = Field::pack({0, 65535});
    Generation g(layout, {field, field}, 17);
    Overflow::Work work;
    auto code = [&](Word i, Word fp = 0) {
      return layout.mask | ((fp | (i << Layout::fp_bits)) << layout.shift);
    };
    auto put = [&](Word k, Word v) { g.write(g.probe(k), k, {}, v, work); };
    for (unsigned i = 0; i < 449; ++i)
      put(code(i), i);
    auto outlier = code(0, 24);
    put(outlier, 65536);
    auto stale = g.probe(code(0, 48));
    CHECK(stale.ctrl == g.probe(outlier).ctrl);
    stale.ctrl->mark(stale.q);
    for (unsigned i = 0; i < 8; ++i)
      g.erase(g.probe(code(i)), code(i), {i});
    g.population = 442;
    CHECK(g.at(1).queued() && g.at(1).size() == 418);
    Scratch rows;
    for (unsigned i = 0; i < 256; ++i)
      rows.codes[i] = code(i + 32);
    Failures failures;
    edit_wave<true, false>(work, g, nullptr, rows.view(256), failures, Erasure{});
    CHECK(!failures.count && g.population == 186);
    for (unsigned i = 0; i < 256; ++i)
      CHECK(rows.found[i] && rows.values[i] == i + 32);
    CHECK(!stale.maybe() && !stale.ctrl->vacant());
    CHECK(g.at(1).size() == 154 && g.values.outliers() == 1);
    CHECK(g.lookup(outlier).value == 65536);
    while (work.step(g.salt)) {}
    for (unsigned i = 0; i < 449; ++i) {
      auto x = g.lookup(code(i));
      CHECK(x.found == ((8 <= i && i < 32) || i >= 288));
      if (x.found)
        CHECK(x.value == i);
    }
    CHECK(g.lookup(outlier).value == 65536);
  }
}

// All addresses in an edit wave can be chosen before any edits take
// effect. Force a contested vacancy, a false fingerprint, a deletion
// and a move to overflow before the next use of the same key. Only the
// edits of one key have an order.
void ordered_edits() {
  for (bool half : {false, true}) {
    Layout layout(1, half);
    auto field = Field::pack({0, 127});
    Generation g(layout, {field, field}, 7);
    auto key = [&](unsigned fp, Word suffix) {
      return layout.mask | ((fp | (suffix << Layout::fp_bits)) << layout.shift);
    };
    const Word a = key(3, 1), b = key(6, 2), c = key(3, 3);
    CHECK(layout.bucket(a) == layout.bucket(b) && layout.bucket(b) == layout.bucket(c));
    Overflow::Work work;
    auto run = [&](const auto& codes, const auto& edits, const auto& prior) {
      Scratch data;
      unsigned n = unsigned(codes.size()), calls = 0;
      Failures failures;
      std::copy(codes.begin(), codes.end(), data.codes);
      edit_wave<true, false>(work, g, nullptr, data.view(n), failures,
                             [&](unsigned i, Answer before) noexcept {
                               CHECK(before.value == prior[i]);
                               CHECK(before.found == (prior[i] != 0));
                               ++calls;
                               return Answer{edits[i], edits[i] != 0};
                             });
      CHECK(calls == n && !failures.count);
      for (unsigned i = 0; i < n; ++i) {
        CHECK(data.values[i] == prior[i]);
        CHECK(data.found[i] == (prior[i] != 0));
      }
    };
    run(std::array{a, b, c, b}, std::array{11u, 12u, 13u, 14u}, std::array{0u, 0u, 0u, 12u});
    // Both a updates retain the lane. The next fingerprint also
    // matches a, but c needs another lane. Execute c exactly once.
    run(std::array{a, a, c, b}, std::array{15u, 11u, 13u, 14u}, std::array{11u, 15u, 13u, 14u});
    run(std::array{a, c, a, b, b, c}, std::array{0u, 18u, 21u, 1000u, 23u, 0u},
        std::array{11u, 13u, 0u, 14u, 1000u, 18u});
    CHECK(g.population == 2 && g.lookup(a).value == 21 && g.lookup(b).value == 23);
    CHECK(!g.lookup(c).found);
    // After promotion a's old suffix can still match. Only a fresh
    // check of the lane can distinguish stale bytes from a live value.
    run(std::array{a, a, a, a}, std::array{22u, 300u, 24u, 25u}, std::array{21u, 22u, 300u, 24u});
    CHECK(g.population == 2 && g.lookup(a).value == 25);
  }
}
int main() {
  inverse();
  packing();
  lane_masks();
  collision();
  backfill();
  ordered_edits();
  std::cout << "geometry passed: inverse, global buckets, packed boundaries and exact collisions\n";
}
