// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <absl/container/flat_hash_map.h>
#include <folly/container/F14Map.h>

#include <array>

#include "native.hpp"

namespace {
using namespace lab;
using namespace lab::slice;

using DefaultMap = absl::flat_hash_map<Word, Word>;
using Abseil = absl::flat_hash_map<Word, Word, DefaultMap::hasher, DefaultMap::key_equal, MapAlloc>;
using F14 = folly::F14FastMap<Word, Word, folly::f14::DefaultHasher<Word>,
                              folly::f14::DefaultKeyEqual<Word>, MapAlloc>;

// Keep lookahead inside the caller's window and the current operation.
// Both the hint and any token work are on the clock.
struct Prefetch {
  static void each(auto& map, const Input& w, Run run, auto use) {
    if (w.c.window == 1)
      return InOrder::each(map, w, run, use);
    for (auto i = run.first; i < run.first + run.length;) {
      const auto end = std::min(run.first + run.length, i + w.c.window);
      while (i < end) {
        constexpr size_t block = 32;
        auto n = std::min(block, end - i);
        if constexpr (requires { map.prehash(Word{}); }) {
          std::array<folly::F14HashToken, block> tokens;
          for (size_t j = 0; j < n; ++j) {
            tokens[j] = map.prehash(w.requests[i + j]);
            map.prefetch(tokens[j]);
          }
          for (size_t j = 0; j < n; ++j)
            use(i + j, tokens[j]);
        } else {
          for (size_t j = 0; j < n; ++j)
            map.prefetch(w.requests[i + j]);
          for (size_t j = 0; j < n; ++j)
            use(i + j);
        }
        i += n;
      }
    }
  }
};
}  // namespace

int main(int argc, char** argv) {
  constexpr Participant participants[] = {
      {"ikeaht", ikeaht},
      {"boost", flat_map},
      {"abseil", [](Trial& t) { t.measure<Native<Abseil>>(); }},
      {"f14", [](Trial& t) { t.measure<Native<F14>>(); }},
      {"abseil_prefetch", [](Trial& t) { t.measure<Native<Abseil, Prefetch>>(); }},
      {"f14_prefetch", [](Trial& t) { t.measure<Native<F14, Prefetch>>(); }},
  };
  return run(argc, argv, participants);
}
