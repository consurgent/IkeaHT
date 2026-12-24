// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <ikea/ht/types.hpp>

#include "../check.hpp"
#include "index.hpp"

static_assert(!ht::version.empty());

int main() {
  // The final buffered row starts a half step in this translation
  // unit. Reassign with the two generations still active.
  ht::config options;
  options.initial_capacity = rows - 1;
  options.seed = 42;
  Index t(options);
  bool finished = false;
  auto pending = build(t, finished);
  pending.close();
  CHECK(!finished);
  while (t.pending())
    t.progress();
  CHECK(finished && t.stats().migrating && t.stats().source_entries);
  CHECK(t.resize_shards(2));
  auto edits = t.prepare(0, [](ht::completion c) noexcept { CHECK(c && c.processed == 2); });
  auto add = edits.bind(ht::op::modify, [](auto, bool found, auto& v) noexcept {
    CHECK(found);
    ++v;
  });
  add(0);
  add(0);
  edits.close();
  while (t.pending()) {
    t.progress(0);
    t.progress(1);
  }
  while (!t.settled()) {
    t.maintain(0);
    t.maintain(1);
  }
  CHECK(t.size() == rows && t.freeze(2));
  verify(t);
  while (!t.settled())
    t.maintain(0);
}
