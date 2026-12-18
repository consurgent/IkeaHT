// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <random>
#include <vector>

#include "case.hpp"

namespace lab {
// Generate a single ordered input before dividing it among the producers.
// Draw membership once per independent key. A repeat includes the original
// membership decision. With no repetition this consumes three draws per row.
inline void generate(Config& c, auto&& accept, unsigned rotation = 0) {
  struct Query {
    unsigned row;
    bool hit;
  };
  // Keep the table, identities and placement fixed. Only query draws vary.
  std::mt19937_64 rng(c.seed + rotation * 0x9e3779b97f4a7c15ull);
  std::vector<Query> first(std::min(c.spacing, c.requests));
  std::array<Word, 256> wave{};
  unsigned used = 0, last = 0;
  Word previous = 0;
  auto finish = [&] {
    auto end = wave.begin() + used;
    std::sort(wave.begin(), end);
    c.duplicates += end - std::unique(wave.begin(), end);
    used = 0;
  };
  c.hits = c.adjacent = c.duplicates = c.trace = 0;
  for (unsigned i = 0; i < c.requests; ++i) {
    auto phase = c.phase ? i / c.phase : 0;
    bool uniform = phase & 1;
    auto offset = c.phase ? i % c.phase : i;
    auto& q = first[offset % c.spacing];
    if (uniform || (offset / c.spacing) % c.repeats == 0) {
      q.hit = rng() % 100 < c.hit;
      bool hot = (rng() % 100 < c.skew) && !uniform;
      auto pool = q.hit || !c.absent ? c.entries : c.absent;
      auto pick = rng();
      q.row = hot ? (pick % std::min(pool, c.hot) + Word(phase / 2) * c.hot) % pool : pick % pool;
    }
    auto key = encode(c, q.row, !q.hit);
    auto producer = unsigned(Word(i) * c.workers / c.requests);
    if (used == wave.size() || producer != last)
      finish();
    c.hits += q.hit;
    c.adjacent += i && producer == last && key == previous;
    c.trace = (c.trace ^ key) * 0x9E3779B185EBCA87ull + q.hit;
    last = producer;
    previous = key;
    wave[used++] = key;
    accept(producer, key, q.row, q.hit);
  }
  finish();
}
}  // namespace lab
