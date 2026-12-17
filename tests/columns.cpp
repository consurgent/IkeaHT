// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <ikea/ht.hpp>

#include "check.hpp"

namespace ht = ikea::ht;
using Word = std::uint64_t;
struct Tiny {
  unsigned char bytes[3];
};
static_assert(sizeof(Tiny) == 3);

template <class T>
concept CanStore = requires {
  typename ht::table<T>;
  typename ht::table<unsigned, T>;
};
static_assert(CanStore<Tiny> && CanStore<std::array<unsigned char, 8>>);
static_assert(CanStore<float> && CanStore<double>);
static_assert(!CanStore<const unsigned> && !CanStore<unsigned[2]>);
static_assert(!CanStore<std::array<unsigned char, 9>>);

void membership() {
  ht::table<Word> seen({.initial_capacity = 35000, .seed = 265});
  std::array<Word, 400> ids{};
  for (size_t i = 0; i < ids.size(); ++i)
    ids[i] = i % 183;
  ids.back() = Word{1} << 55;
  unsigned finished = 0;
  auto h = seen.prepare([&](ht::completion c) noexcept {
    CHECK(c && c.submitted == 804 && c.delivered == 802);
    ++finished;
  });
  auto inserted = h.bind(ht::op::set, [&](ht::result<Word> r) {
    CHECK(r.key == ids[r.index]);
    CHECK(r.found == (r.index >= 183 && r.index + 1 < ids.size()));
  });
  inserted(ids);
  auto toggle = h.bind(ht::op::modify, [](Word, bool found) noexcept { return !found; });
  toggle(2);
  h.bind(ht::op::erase)(3);
  auto get = h.bind(ht::op::get, [](auto r) { CHECK(r.found == (r.key != 2 && r.key != 3)); });
  get(ids);
  get(2);
  get(3);
  h.close();
  while (seen.pending())
    seen.progress();
  auto s = seen.stats();
  CHECK(finished == 1 && seen.size() == 182 && s.key_bytes == 0 && s.value_bytes == 0);
  CHECK(s.overflow_entries >= 1);
}
void combine() {
  ht::table<Tiny, unsigned> sums;
  ht::completion end;
  auto h = sums.prepare([&](ht::completion s) noexcept { end = s; });
  const Tiny ids[] = {{{1, 2, 3}}, {{3, 2, 1}}, {{1, 2, 3}}, {{1, 2, 3}}, {{1, 2, 3}}};
  const unsigned amounts[] = {2, 10, 7, 0, 9};
  unsigned visits = 0;
  auto combine = h.bind(
      ht::op::combine,
      [](Tiny, bool, unsigned& total, unsigned add) noexcept {
        total += add;
        return add ? ht::modify_action::keep : ht::modify_action::erase;
      },
      [&](auto r) {
        unsigned prior[] = {0, 0, 2, 9, 0};
        CHECK(r.index < 5 && r.value == prior[r.index] && r.found == (r.value != 0));
        ++visits;
      });
  CHECK(combine(ids, amounts) == 0);
  h.bind(ht::op::get,
         [](auto r) { CHECK(r.found && r.value == (r.key.bytes[0] == 1 ? 9u : 10u)); })(ids);
  h.close();
  while (sums.pending())
    sums.progress();
  CHECK(visits == 5 && sums.size() == 2 && end && end.delivered == 10);
}

int main() {
  membership();
  combine();
}
