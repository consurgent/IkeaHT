// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <ikea/ht.hpp>

namespace ht = ikea::ht;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::uint8_t;

template <class K, class V, unsigned Tag = 0>
bool exercise(unsigned salt) {
  ht::table<K, V> t({.initial_capacity = 40000});
  std::array<K, 23> keys;
  std::array<V, 23> values;
  for (std::size_t j = 0; j < keys.size(); ++j) {
    keys[j] = K(salt + j);
    values[j] = V(1 + j);
  }

  bool ok = true;
  auto finish = [&](ht::completion c) noexcept { ok &= bool(c); };
  auto h = t.prepare(finish);
  auto set = h.bind(ht::op::set);
  auto add = h.bind(ht::op::modify, [](K, bool, V& v) noexcept { v += 2 + Tag; });
  auto get = h.bind(ht::op::get, [&](auto r) {
    ok &= r.found && r.value == V(3 + Tag + r.index - 2 * keys.size());
  });
  set(keys, values);
  add(keys);
  get(keys);
  h.close();
  while (t.pending())
    t.progress();
  if (!ok || t.size() != keys.size())
    return false;
#if IKEA_HT_AUDIT_TEAM
  if (!t.resize_shards(2))
    return false;
  for (unsigned i = 0; i < t.workers(); ++i)
    while (t.maintain(i)) {}
  // One thread drives two logical workers. Each lane needs at most
  // two credits before service starts, even if all keys route together.
  unsigned rows = 0;
  auto team = t.prepare(1, finish);
  auto erase = team.bind(ht::op::erase, [&](auto r) { ok &= r.found; });
  auto scan = team.bind(ht::op::scan, [&](auto r) {
    ok &= r.key != keys.front() && r.value == V(r.key - salt + 3 + Tag);
    ++rows;
  });
  erase(keys.front());
  scan();
  team.close();
  while (t.pending())
    for (unsigned i = 0; i < t.workers(); ++i)
      t.progress(i);
  ok &= t.resize_shards(1);
  while (t.maintain()) {}
  ok &= t.freeze(2);
  ok &= rows == keys.size() - 1 && rows == t.size();
#if IKEA_HT_AUDIT_PHASES
  // Each added client now binds two more distinct visitors and resumes writes.
  while (t.maintain()) {}
  unsigned collected = 0;
  bool stop = false;
  for (unsigned i = 0; i != 2; ++i) {
    auto part = t.prepare(i);
    auto each = part.bind(ht::op::scan, [&](auto r) {
      ok &= r.value == V(r.key - salt + 3 + Tag);
      ++collected;
    });
    each(ht::scan_scope::partition);
    if (!i) {
      auto search = part.bind(ht::op::scan, [&](auto r) {
        if (r.key != keys.back())
          return ht::scan_action::next;
        stop = true;
        return ht::scan_action::stop;
      });
      search();
    }
    part.close();
    while (!part.done())
      t.progress(i);
    ok &= part.outcome() && part.outcome().scan_stopped == (i == 0);
  }
  if (!stop || collected != rows || !t.unfreeze())
    return false;
  auto change = t.prepare();
  auto add_back = change.bind(ht::op::set);
  add_back(keys.front(), V(1));
  change.close();
  while (!change.done())
    t.progress();
  ok &= change.outcome() && t.size() == keys.size();
#endif
#endif
  return ok;
}

int main(int argc, char**) {
  bool ok = exercise<uint64_t, uint64_t>(argc);
  ht::table<uint32_t> seen;
  auto h = seen.prepare([&](ht::completion c) noexcept { ok &= bool(c); });
  auto insert = h.bind(ht::op::set);
  auto contains = h.bind(ht::op::get, [&](auto r) { ok &= r.found; });
  insert(argc);
  contains(argc);
  h.close();
  while (seen.pending())
    seen.progress();
#if IKEA_HT_AUDIT_TYPES
  ok &= exercise<uint32_t, uint32_t>(argc);
  ok &= exercise<uint32_t, uint64_t>(argc);
  ok &= exercise<uint64_t, uint16_t>(argc);
  ok &= exercise<uint64_t, std::int64_t>(argc);
  ok &= exercise<uint32_t, uint8_t>(argc);
#elif IKEA_HT_AUDIT_CALLBACKS
  ok &= exercise<uint64_t, uint64_t, 1>(argc);
  ok &= exercise<uint64_t, uint64_t, 2>(argc);
  ok &= exercise<uint64_t, uint64_t, 3>(argc);
  ok &= exercise<uint64_t, uint64_t, 4>(argc);
  ok &= exercise<uint64_t, uint64_t, 5>(argc);
#endif
  return ok ? 0 : 1;
}
