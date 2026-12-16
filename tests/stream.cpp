// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <ikea/ht.hpp>
#include <iostream>
#include <random>
#include <unordered_map>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using Word = std::uint64_t;
struct Row {
  Word key;
  bool found;
  Word value;
};

void check_stream(unsigned width) {
  std::mt19937_64 random(width * 313);
  ht::table<Word, Word> t({.initial_capacity = 38223, .seed = width, .probe_width = width});
  std::vector<Row> expected;
  std::vector<bool> received;
  std::unordered_map<Word, Word> truth;
  unsigned finishes = 0;
  auto h = t.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.submitted == expected.size() && c.delivered == expected.size());
    ++finishes;
  });
  auto prior = [&](auto r) {
    auto row = expected.at(r.index);
    CHECK(r.key == row.key && r.value == row.value && r.found == row.found);
    CHECK(!received[r.index]);
    received[r.index] = true;
  };
  auto get = h.bind(ht::op::get, prior);
  auto set = h.bind(ht::op::set, prior);
  auto del = h.bind(ht::op::erase, prior);
  auto add = h.bind(
      ht::op::modify,
      [](Word key, bool found, Word& v) noexcept {
        v += (key & 15) + 1;
        return found && v % 8 == 0 ? ht::modify_action::erase : ht::modify_action::keep;
      },
      prior);
  for (unsigned call = 0; call < 720; ++call) {
    unsigned op = random() % 4;
    unsigned n = call % 3 ? random() % 650 : 1;
    std::vector<Word> keys(n), values(n);
    auto first = expected.size();
    for (unsigned i = 0; i < n; ++i) {
      auto k = keys[i] = random() % ((call % 8 == 1) ? 8 : 35003);
      if (call > 125 && i % 18 == 0)
        keys[i] = k | Word{1} << 63;
      k = keys[i];
      auto p = truth.find(k);
      bool found = p != truth.end();
      auto before = found ? p->second : 0;
      expected.push_back({k, found, before});
      received.push_back(false);
      if (op == 1) {
        values[i] = (call > 123 && i % 31 == 0) ? random() : random() % 127;
        truth[k] = values[i];
      } else if (op == 2)
        truth.erase(k);
      else if (op == 3) {
        auto after = before + (k & 15) + 1;
        if (found && after % 8 == 0)
          truth.erase(k);
        else
          truth[k] = after;
      }
    }
    auto index = op == 0   ? get(keys)
                 : op == 1 ? set(keys, values)
                 : op == 2 ? del(keys)
                           : add(keys);
    CHECK(first == index);
    if (call % 29 == 0)
      t.progress();
    CHECK(!finishes);
  }
  h.close();
  CHECK(!finishes);
  while (t.pending())
    t.progress();
  CHECK(finishes == 1);
  CHECK(t.size() == truth.size());
  for (bool value : received)
    CHECK(value);
}

int main() {
  for (unsigned width : {1u, 7u, 32u, 69u, 128u, 255u, 256u})
    check_stream(width);
  std::cout << "checked mixed spans, repeated edits, outliers, prior results and completion\n";
}
