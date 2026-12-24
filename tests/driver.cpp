// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <atomic>
#include <ikea/ht.hpp>
#include <thread>

#include "../examples/drivers.hpp"
#include "check.hpp"

namespace ht = ikea::ht;
struct Failure {};

// Start a real peer, then refuse the second. The first must be released
// without submitting anything or needing service from the missing peer.
struct Partial {
  std::thread peer;

  template <class F>
  Partial(F run, unsigned i) {
    if (i == 2)
      throw Failure{};
    peer = std::thread(run, i);
  }
  void join() { peer.join(); }
};

int main() {
  ht::config options;
  options.seed = 19;
  options.workers = 3;
  options.box_capacity = 3;
  options.credits = 2;
  ht::table<unsigned, unsigned> t(options);
  try {
    example::drive<Partial>(t, [](unsigned, auto&, const auto&) { CHECK(false); });
    CHECK(false);
  } catch (Failure) {}
  CHECK(!t.pending() && !t.size());

  // A failure after acceptance still needs the early-returning producer
  // to drive its owner. No captured output may be destroyed on the way out.
  std::array<unsigned, 3> delivered{};
  try {
    example::drive(t, [&](unsigned i, auto& h, const auto& stop) {
      if (i == 2)
        return;
      auto set = h.bind(ht::op::set, [&, i](auto) { ++delivered[i]; });
      if (i == 0) {
        for (unsigned k = 0; k < 301; ++k)
          set(k, k);
        throw Failure{};
      }
      for (unsigned k = 0; k < 1000 && !stop; ++k)
        set(1000 + k, k);
    });
    CHECK(false);
  } catch (Failure) {}
  CHECK(!t.pending() && delivered[0] == 301 && t.size() == 301 + delivered[1]);

  // A visitor exception is observed separately in the producer's outcome.
  auto results = example::drive(t, [&](unsigned i, auto& h, const auto&) {
    if (i == 1) {
      auto get = h.bind(ht::op::get, [](auto r) {
        CHECK(r.found && r.key == r.value);
        throw Failure{};
      });
      for (unsigned k = 0; k < 301; ++k)
        get(k);
    }
  });
  CHECK(results[0] && results[2] && !results[1] && results[1].callback_error);
  CHECK(results[1].processed == 301 && results[1].delivered == 301 && !t.pending());
}
