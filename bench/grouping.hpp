// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "application.hpp"

namespace lab {
// One shared index per participant. Each event increments exactly once.
// Only worker zero enumerates, with all mutable owners still serving it.
struct Grouping {
  Workload c;
  std::vector<Word> keys;
  Counts reference;
  Counts output;
  size_t reserve;
  explicit Grouping(Workload workload)
      : c(workload), reserve((Word(c.requests) * c.reserve + 99) / 100) {
    c.pin(0);
    if (c.dataset == "demo") {
      keys.resize(c.requests);
      for (size_t i = 0; i < keys.size(); ++i)
        keys[i] = scramble(c.seed + i / 4) % 4096;
    } else {
      keys = column("IKEA_HT_TRAIN");
      check(keys.size() >= c.requests, "insufficient event rows");
      auto offset = scramble(c.seed) % keys.size();
      std::rotate(keys.begin(), keys.begin() + offset, keys.end());
      keys.resize(c.requests);
    }
    if (c.labels == "mixed")
      for (auto& x : keys)
        x = scramble(c.seed ^ x);
    if (c.order == "shuffle")
      shuffle_rows(keys, c.seed);
    if (c.order == "sorted")
      std::sort(keys.begin(), keys.end());
    for (auto x : keys)
      c.trace = (c.trace ^ x) * 0x9E3779B185EBCA87ull;
    output.reserve(keys.size());
  }

  // Timed rotations share a reference. A fresh memory trial builds
  // it only after sampling so temporary allocations cannot change the
  // allocator's policy for the two tables.
  void prepare_reference() {
    auto sorted = keys;
    std::sort(sorted.begin(), sorted.end());
    Word top = 0;
    for (auto k : sorted) {
      if (reference.empty() || reference.back().first != k)
        reference.emplace_back(k, 0);
      top = std::max(top, ++reference.back().second);
    }
    c.entries = reference.size();
    c.hits = c.requests - c.entries;
    for (unsigned w = 0; w < c.workers; ++w)
      repetitions(c, events(w));
    c.fields = ",dataset,labels,top";
    c.outcomes = "," + c.dataset + "," + c.labels + "," + std::to_string(top);
  }
  Keys events(unsigned w) const {
    size_t i = keys.size() * w / c.workers;
    return Keys(keys).subspan(i, keys.size() * (w + 1) / c.workers - i);
  }

  void trial(const std::string& path, unsigned rep, unsigned position) {
    auto t = aggregate(path, [] {});
    verify();
    report(c, rep, position, path, t);
  }

  // The memory replay observes the live map and the complete output
  // together. The normal timing driver does no sampling here.
  Timing aggregate(const std::string& path, auto observe) {
    auto m = c.workers;
    output.clear();
    std::barrier gate(m);
    bool actual = path == "ikeaht";
    check(actual || path == "boost", "unknown group strategy");
    std::unique_ptr<Library> library;
    std::atomic_size_t allocated = 0;
    std::unique_ptr<Flat> flat;
    std::unique_ptr<Concurrent> shared;
    Word setup = 0, scan = 0;
    Timing t = measure(c, [&](unsigned w) {
      auto x = events(w);
      auto start = clock_ns();
      if (!w) {
        if (actual) {
          library = std::make_unique<Library>(c.seed, m, reserve, c.width, c.depth, c.probes);
          library->start();
        } else if (m == 1) {
          flat = std::make_unique<Flat>(MapAlloc(&allocated));
          if (reserve)
            flat->reserve(reserve);
        } else {
          shared = std::make_unique<Concurrent>(MapAlloc(&allocated));
          if (reserve)
            shared->reserve(reserve);
        }
        setup = clock_ns() - start;
      }
      gate.arrive_and_wait();
      if (actual)
        library->run(Library::Job::count, w, x, {}, nullptr, c.window);
      else if (flat) {
        for (auto key : x)
          ++(*flat)[key];
      } else {
        for (auto key : x)
          shared->try_emplace_or_visit(key, Word{1}, [](auto& p) { ++p.second; });
      }
      gate.arrive_and_wait();
      auto before = clock_ns();
      if (actual) {
        if (!w)
          library->start();
        gate.arrive_and_wait();
        library->enumerate(w, output);
      } else if (!w) {
        if (flat) {
          for (auto [k, v] : *flat)
            output.emplace_back(k, v);
        } else
          shared->cvisit_all([&](auto& p) { output.emplace_back(p.first, p.second); });
      }
      if (!w)
        scan = clock_ns() - before;
    });
    t.setup = setup;
    t.remaining = scan;
    if (actual) {
      auto s = library->stats();
      t.storage = s.storage;
      t.bytes = s.bytes;
      t.buffers = s.buffers;
      t.boxes = s.boxes;
      t.blocked = s.blocked;
    } else {
      t.boost_api = flat ? "flat.subscript" : "concurrent.try_emplace_or_visit";
      t.storage = flat ? Storage::native(*flat, allocated) : Storage::native(*shared, allocated);
      t.bytes = t.storage.bytes;
    }
    observe();
    // Charge disposal on the coordinator after recording the live sizes.
    Counters pmu;
    if (c.pmu) {
      pmu.open();
      pmu.start();
    }
    auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID), start = clock_ns();
    library.reset();
    flat.reset();
    shared.reset();
    t.release = clock_ns() - start;
    t.cpu += clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
    t.wall += t.release;
    t.launch += t.release;
    if (c.pmu) {
      auto events = pmu.stop();
      for (size_t i = 0; i < events.size(); ++i)
        t.events[i] += events[i];
    }
    return t;
  }

  void verify() {
    std::sort(output.begin(), output.end());
    check(output == reference, "enumerated histogram differs from sorted input");
  }
};
}  // namespace lab
