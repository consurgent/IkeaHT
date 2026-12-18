// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <ikea/ht/detail/control.hpp>
#include <ikea/ht/detail/layout.hpp>
#include <ikea/ht/detail/packing.hpp>
#include <ikea/ht/detail/transfer.hpp>
#include <ikea/ht/detail/unpack.hpp>
#include <ikea/ht/detail/word.hpp>
#include <random>
#include <vector>

#include "check.hpp"

using namespace ikea::ht::detail;
void residue() {
  Ctrl c{};
  for (unsigned first = 0; first < 1u << 16; first += 32) {
    for (unsigned i = 0; i < 32; ++i)
      c.lanes[i] = uint16_t(first + i);
    for (unsigned threshold : {1u, 2u}) {
      auto split = thirds(c, threshold);
      for (unsigned i = 0; i < 32; ++i)
        CHECK(((split >> i) & 1) == (Ctrl::fp(first + i) % 3 >= threshold));
    }
    for (unsigned bit = 0; bit < Layout::fp_bits; ++bit) {
      auto mask = fp_bit(c, bit);
      for (unsigned i = 0; i < 32; ++i)
        CHECK(((mask >> i) & 1) == (((first + i) >> bit) & 1));
    }
  }
}

void packed() {
  std::mt19937_64 rng(903);
  for (unsigned stride = 0; stride <= 13; ++stride)
    for (unsigned repeat = 0; repeat < 2000; ++repeat) {
      std::array<byte, 32 * 13 + 2> input, output;
      for (auto& x : input)
        x = byte(rng());
      output.fill(byte{0xbd});
      Ctrl in{}, out{};
      for (auto& x : in.lanes)
        x = (rng() | Ctrl::live);
      for (auto& x : out.lanes)
        x = uint16_t(rng()) & Ctrl::summary;
      unsigned start = rng() % 33;
      if (start)
        out.publish(start - 1, rng());
      if (start > 2)
        out.publish(0, rng());
      auto expected = output;
      Ctrl from = in, to = out;
      unsigned mask = rng(), count = 0;
      for (unsigned m = mask; m && start + count < 32; m &= m - 1) {
        unsigned lane = std::countr_zero(m);
        to.publish(start + count, from.lanes[lane]);
        from.erase(lane);
        for (unsigned i = 0; i < stride; ++i)
          expected[1 + (start + count) * stride + i] = input[lane * stride + i];
        ++count;
      }
      CHECK(append_packed(in, input.data(), mask, out, output.data() + 1, stride) == count);
      CHECK(expected == output && !std::memcmp(&from, &in, sizeof(in)) &&
            !std::memcmp(&out, &to, sizeof(out)));
    }
}

// Decode at the end of a region with exactly one guard line. Exercise
// partial output on either side of every vector boundary and holes left
// by erasures, including a zero-byte set and the widest map.
void unpack() {
  std::mt19937_64 random(831);
  auto field = [&](unsigned n) {
    auto mask = ones(8 * n);
    return Field{random() & ~mask, mask, n};
  };
  for (unsigned k = 0; k <= 5; ++k)
    for (unsigned v = 0; v <= 8; ++v) {
      Packing fmt(field(k), field(v));
      std::vector<byte> slots(1 + 32 * fmt.stride + 64);
      for (auto& x : slots)
        x = byte(random());
      Ctrl ctrl;
      for (auto& x : ctrl.lanes)
        x = uint16_t(random()) | Ctrl::live;
      for (unsigned pass = 0; pass < 48; ++pass) {
        Layout g(1u << (random() % 15), pass % 4 != 0);
        Decoder rows{ctrl, slots.data() + 1, fmt, g.origin(300 + pass % 3)};
        unsigned mask = pass < 8 ? ~0u : unsigned(random());
        unsigned n = unsigned(std::popcount(mask));
        for (unsigned take = 0; take <= n; ++take) {
          std::array<Word, 33> keys{}, values{};
          keys[take] = values[take] = 123;
          auto selected = first_lanes(mask, take);
          rows.unpack(selected, keys.data(), values.data());
          unsigned remaining = mask;
          for (unsigned i = 0; i < take; ++i) {
            auto row = rows.at(std::countr_zero(remaining));
            CHECK(keys[i] == row.code && values[i] == row.value);
            remaining &= remaining - 1;
          }
          CHECK(selected == (mask ^ remaining));
          CHECK(keys[take] == 123 && values[take] == 123);
        }
      }
    }
}

void layout() {
  for (unsigned low = 0; low < 8; ++low) {
    Ctrl c{};
    for (unsigned j = 0; j < 32; ++j) {
      auto q = 8 * j + low;
      CHECK(!c.maybe(q));
      c.mark(q);
      CHECK(c.maybe(q));
    }
  }
  std::mt19937_64 random(183);
  for (auto g = Layout(1, false);; g = g.next()) {
    auto address_bits = unsigned(std::bit_width(g.mask));
    CHECK(g.shift <= address_bits && address_bits - g.shift <= 3);
    for (unsigned j = 0; j < 8000; ++j) {
      auto x = random();
      auto q = x >> g.shift;
      CHECK(g.origin(g.bucket(x)).code(Ctrl::fp(q), q >> Layout::fp_bits) == x);
    }
    if (g.half() && g.regions == Layout::max_regions)
      break;
  }
}
int main() {
  residue();
  packed();
  unpack();
  layout();
}
