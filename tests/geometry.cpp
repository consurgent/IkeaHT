// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <ikea/ht/detail/storage.hpp>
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
        CHECK(g.code(b, Ctrl::fp(q), q >> Layout::fp_bits) == x);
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
int main() {
  inverse();
  packing();
  collision();
  std::cout << "geometry passed: inverse, global buckets, packed boundaries and exact collisions\n";
}
