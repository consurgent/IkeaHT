// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <ikea/ht/detail/control.hpp>
#include <ikea/ht/detail/layout.hpp>
#include <ikea/ht/detail/transfer.hpp>
#include <ikea/ht/detail/word.hpp>
#include <random>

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
      CHECK(g.code(g.bucket(x), Ctrl::fp(q), q >> Layout::fp_bits) == x);
    }
    if (g.half() && g.regions == Layout::max_regions)
      break;
  }
}
int main() {
  residue();
  packed();
  layout();
}
