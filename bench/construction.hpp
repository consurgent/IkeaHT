// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "parallel.hpp"

namespace lab {
// One build per observation. Charge reservation, setup, first touch and
// outstanding work. Compare all values after stopping the clock.
struct Construction {
  Config c;
  std::vector<Word> keys, values;
  explicit Construction(Config config) : c(std::move(config)) { build_input(c, keys, values); }
  void trial(const std::string& path, unsigned rep, unsigned position) {
    size_t reserve = (Word(c.entries) * c.reserve + 99) / 100;
    if (c.workers > 1) {
      ParallelBuild team(c, path, keys, values, reserve);
      report(c, rep, position, path, team.run());
      return;
    }
    std::unique_ptr<Library> library;
    std::atomic_size_t allocated{};
    std::unique_ptr<Flat> boost;
    Timing t;
    Counters pmu;
    if (c.pmu) {
      pmu.open();
      pmu.start();
    }
    auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID), start = clock_ns(), finish = start;
    if (path == "ikeaht") {
      library = std::make_unique<Library>(c.seed, 1, reserve, c.width, c.depth, c.probes);
      t.setup = clock_ns() - start;
      library->run(Library::Job::build, 0, keys, values, nullptr, c.window);
      finish = clock_ns();
      t.steps = library->settle(0);
    } else if (path == "boost") {
      t.boost_api = "flat.insert_or_assign";
      boost = std::make_unique<Flat>(MapAlloc(&allocated));
      if (reserve)
        boost->reserve(reserve);
      t.setup = clock_ns() - start;
      for (size_t i = 0; i < keys.size(); ++i)
        boost->insert_or_assign(keys[i], values[i]);
      finish = clock_ns();
    } else
      throw std::invalid_argument("unknown construction strategy " + path);
    auto end = clock_ns();
    t.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
    if (c.pmu)
      t.events = pmu.stop();
    t.wall = t.launch = end - start;
    t.participants.emplace_back(t.wall, t.cpu);
    t.remaining = end - finish;
    if (boost) {
      t.storage = Storage::native(*boost, allocated);
      t.bytes = t.storage.bytes;
    }
    if (library) {
      auto stats = library->stats();
      t.storage = stats.storage;
      t.bytes = stats.bytes;
      t.buffers = stats.buffers;
      t.boxes = stats.boxes;
    }
    check((library ? library->stats().entries : boost->size()) == keys.size(),
          "constructed population mismatch");
    std::vector<Word> found(c.entries);
    if (library)
      library->run(Library::Job::lookup, 0, keys, {}, found.data(), c.window);
    else
      for (size_t i = 0; i < keys.size(); ++i)
        found[i] = boost->at(keys[i]);
    check(found == values, "construction returned wrong values");
    report(c, rep, position, path, t);
  }
};
}  // namespace lab
