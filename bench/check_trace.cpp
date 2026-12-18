// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include <iostream>

#include "../tests/check.hpp"
#include "grams.hpp"
#include "selection.hpp"
#include "slice/adapter.hpp"
#include "trace.hpp"

using namespace lab;

void random_input() {
  for (auto domain : {"dense", "wide", "spaced"})
    for (auto fraction : {0, 40, 100}) {
      Config c;
      c.domain = domain;
      c.hit = fraction;
      c.requests = 4097;
      c.skew = 54;
      std::mt19937_64 rng(c.seed);
      Word hits = 0, index = 0;
      generate(c, [&](unsigned producer, Word key, unsigned row, bool hit) {
        bool expected = rng() % 100 < c.hit;
        bool hot = rng() % 100 < c.skew;
        auto at = rng() % (hot ? 4 : c.entries);
        CHECK(key == encode(c, at, !expected) && row == at && hit == expected);
        CHECK(producer == index * c.workers / c.requests);
        ++index;
        hits += expected;
      });
      CHECK(c.hits == hits && c.requests == index);
    }
}

void repeated_blocks() {
  Config c;
  c.hit = 0;
  c.absent = 20000;
  c.spacing = 64;
  c.repeats = 4;
  c.requests = 257;
  c.workers = 1;
  std::vector<Word> keys;
  generate(c, [&](unsigned, Word key, unsigned row, bool hit) {
    CHECK(!hit && row < c.absent);
    if (keys.size() >= 64 && keys.size() < 256)
      CHECK(keys[keys.size() % 64] == key);
    keys.push_back(key);
  });
  CHECK(c.duplicates >= 192 && c.hits == 0);
  c.skew = 100;
  c.spacing = c.hot = 1;
  c.phase = 31;
  c.hit = 100;
  unsigned i = 0;
  generate(c, [&](unsigned, Word key, unsigned row, bool hit) {
    auto part = i++ / c.phase;
    if (part % 2 == 0)
      CHECK(hit && row == part / 2 && key == encode(c, row));
  });
  CHECK(c.hits == c.requests);
  c.workers = 4;
  c.phase = 0;
  generate(c, [](auto...) {});
  CHECK(c.duplicates == c.requests - c.workers && c.adjacent == c.duplicates);
}

void normalized_text() {
  std::string bytes;
  for (unsigned i = 0; i < 268; ++i)
    bytes.push_back(char(i));
  auto symbol = [](unsigned char b) {
    if ('A' <= b && b <= 'Z')
      b += 32;
    auto j = std::string_view("abcdefghijklmnopqrstuvwxyz .,'-").find(char(b));
    return std::min<size_t>(j, 31);
  };
  for (unsigned chunk : {1, 7, 17, 256, 512}) {
    text::Grams g(bytes);
    std::vector<Word> v(chunk);
    size_t i = 0;
    while (auto n = g.take(v)) {
      for (size_t j = 0; j < n; ++j, ++i) {
        Word exact = 0;
        for (size_t h = 0; h < 12; ++h)
          exact = exact * 32 + symbol(bytes[i + h]);
        CHECK(v[j] == exact);
      }
    }
    CHECK(i + 11 == bytes.size());
  }
  CHECK(text::Grams("short").remaining() == 0);
}

// Change one source of predictability at a time. In particular,
// shuffling outcomes must not also shuffle the negative-key stream.
void membership() {
  slice::Options config;
  config.workers = 1;
  config.job = "slice";
  config.entries = 3103;
  config.requests = 9321;
  config.period = 173;
  config.hit = 37;
  config.pattern = "periodic";
  config.validate();
  auto baseline = config;
  slice::Input prior(baseline);
  auto streams = [](const slice::Input& x) {
    std::array<std::vector<Word>, 2> keys;
    for (size_t j = 0; j < x.requests.size(); ++j)
      keys[x.answers[j] != 0].push_back(x.requests[j]);
    return keys;
  };
  for (auto order : {"random", "clustered", "phases"}) {
    auto c = config;
    c.pattern = order;
    slice::Input in(c);
    CHECK(c.hits == baseline.hits && c.trace != baseline.trace);
    CHECK(streams(in) == streams(prior));
    if (c.pattern == "random")
      continue;
    for (size_t first = 0; first < c.requests; first += c.period) {
      auto end = std::min(first + c.period, size_t(c.requests));
      auto hits = [&](const auto& a) {
        return std::count_if(a.begin() + first, a.begin() + end, [](Word x) { return x; });
      };
      CHECK(hits(in.answers) == hits(prior.answers));
      if (c.pattern == "phases" && (first / c.period) % 2 == 0)
        CHECK(std::equal(in.requests.begin() + first, in.requests.begin() + end,
                         prior.requests.begin() + first));
    }
  }
  for (auto domain : {"split_misses", "far_misses"}) {
    auto c = config;
    c.domain = domain;
    slice::Input in(c);
    CHECK(in.keys == prior.keys && in.answers == prior.answers);
    CHECK(c.adjacent == baseline.adjacent && c.duplicates == baseline.duplicates);
    for (size_t i = 0; i < in.requests.size(); ++i) {
      auto prior_key = prior.requests[i];
      bool shifted = !in.answers[i] && (c.domain == "far_misses" || (prior_key & 2));
      CHECK(in.requests[i] == (prior_key | (Word(shifted) << 62)));
    }
  }
}

void join_windows() {
  const std::vector<Word> keys{7, 9, 1, 1, 5, 4, 91, 99, 10, 8, 7};
  for (auto pass :
       {std::vector<std::uint8_t>{}, std::vector<std::uint8_t>{0, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0},
        std::vector<std::uint8_t>(keys.size())})
    for (unsigned w : {1u, 2u, 4u, 43u}) {
      Selection in{keys, pass, w};
      std::vector<Word> expected, seen;
      std::vector<size_t> windows;
      in.each([&](Word key) { expected.push_back(key); });
      auto record = [&](auto input) {
        if constexpr (std::is_same_v<decltype(input), Word>) {
          seen.push_back(input);
          windows.push_back(1);
        } else {
          CHECK(!input.empty());
          seen.insert(seen.end(), input.begin(), input.end());
          windows.push_back(input.size());
        }
      };
      in.submit(record);
      CHECK(seen == expected);
      size_t next = 0;
      for (size_t j = 0; j < keys.size(); j += w) {
        size_t count = 0;
        for (size_t k = j; k < std::min(keys.size(), j + w); ++k)
          count += pass.empty() || pass[k];
        if (count)
          CHECK(windows.at(next++) == count);
      }
      CHECK(next == windows.size());
      seen.clear();
      windows.clear();
      in.buffered = true;
      in.submit(record);
      CHECK(seen == expected);
      CHECK(windows.size() == (expected.size() + w - 1) / w);
      for (size_t j = 0; j < windows.size(); ++j)
        CHECK(windows[j] == std::min<size_t>(w, expected.size() - w * j));
    }
}

int main() {
  join_windows();
  membership();
  normalized_text();
  random_input();
  repeated_blocks();
  Config c;
  for (unsigned width = 1; width <= 8; ++width) {
    c.value_bytes = width;
    Word high = 0;
    for (unsigned i = 0; i < 4096; ++i) {
      auto x = initial_value(c, i);
      CHECK(x > 0 && unsigned(std::bit_width(x)) <= 8 * width);
      high |= x;
    }
    CHECK(unsigned(std::bit_width(high)) == 8 * width);
  }
  c.requests = 25639;
  auto draw = [&](unsigned rotation) {
    generate(
        c, [&](unsigned, Word code, unsigned i, bool hit) { CHECK(code == encode(c, i, !hit)); },
        rotation);
    return c.trace;
  };
  auto initial = draw(0), second = draw(1);
  CHECK(initial != second && draw(0) == initial && draw(1) == second);
  std::cout << "traces passed · input replay, fixed distances, turnover and per-worker counts\n";
}
