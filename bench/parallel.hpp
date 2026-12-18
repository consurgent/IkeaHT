// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "case.hpp"
#include "competitors.hpp"

namespace lab {
// Time complete construction from a contiguous input slice per worker.
struct ParallelBuild {
  struct alignas(64) Worker {
    Word start = 0, ready = 0, submitted = 0, end = 0, cpu = 0, steps = 0;
    Counters::Counts events{};
  };
  const Config& c;
  const std::string& path;
  Keys keys, values;
  const size_t reserve;
  std::unique_ptr<Library> library;
  std::atomic_size_t allocated{};
  std::unique_ptr<Concurrent> concurrent;
  std::vector<Worker> workers;
  std::barrier<> gate;

  ParallelBuild(const Config& config, const std::string& strategy, Keys k, Keys v, size_t n)
      : c(config),
        path(strategy),
        keys(k),
        values(v),
        reserve(n),
        workers(c.workers),
        gate(c.workers) {
    check(path == "ikeaht" || path == "boost", "unknown parallel build strategy");
  }

  std::pair<Keys, Keys> input(unsigned w) const {
    auto first = Word(c.entries) * w / c.workers;
    auto n = Word(c.entries) * (w + 1) / c.workers - first;
    return {keys.subspan(first, n), values.subspan(first, n)};
  }
  void setup(unsigned w) {
    if (!w) {
      if (path == "ikeaht") {
        library = std::make_unique<Library>(c.seed, c.workers, reserve, c.width, c.depth, c.probes);
        library->start();
      } else {
        concurrent = std::make_unique<Concurrent>(MapAlloc(&allocated));
        if (reserve)
          concurrent->reserve(reserve);
      }
    }
    gate.arrive_and_wait();
  }

  void insert(unsigned w, Keys k, Keys v) {
    if (library) {
      library->run(Library::Job::build, w, k, v, nullptr, c.window);
    } else {
      for (size_t i = 0; i < k.size(); ++i)
        concurrent->insert_or_assign(k[i], v[i]);
    }
  }

  void build(unsigned w) {
    c.pin(w);
    auto& local = workers[w];
    auto [k, v] = input(w);
    Counters perf;
    if (c.pmu)
      perf.open();
    gate.arrive_and_wait();
    if (c.pmu)
      perf.start();
    auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    local.start = clock_ns();
    setup(w);
    local.ready = clock_ns();
    insert(w, k, v);
    local.submitted = clock_ns();
    if (library)
      local.steps = library->settle(w);
    local.end = clock_ns();
    local.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
    if (c.pmu)
      local.events = perf.stop();
  }

  void verify() {
    size_t n = 0;
    if (library)
      n = library->stats().entries;
    else
      n = concurrent->size();
    check(n == keys.size(), "wrong parallel build population");
    std::vector<Word> out(keys.size());
    if (library) {
      library->start();
      std::vector<std::jthread> team;
      for (unsigned w = 0; w < c.workers; ++w)
        team.emplace_back([&, w] {
          c.pin(w);
          auto [k, v] = input(w);
          library->run(Library::Job::lookup, w, k, {}, out.data() + (k.data() - keys.data()),
                       c.window);
        });
    } else {
      for (size_t i = 0; i < keys.size(); ++i)
        concurrent->cvisit(keys[i], [&](auto& p) { out[i] = p.second; });
    }
    check(std::equal(out.begin(), out.end(), values.begin()),
          "parallel build returned wrong values");
  }

  Timing run() {
    Timing result;
    std::vector<std::thread> team;
    auto launch = clock_ns();
    for (unsigned w = 0; w < c.workers; ++w)
      team.emplace_back([&, w] { build(w); });
    for (auto& t : team)
      t.join();
    auto first = clock_ns(), latest = launch, ready = launch, submitted = launch, last = launch;
    result.launch = first - launch;
    for (auto& w : workers) {
      first = std::min(first, w.start);
      latest = std::max(latest, w.start);
      ready = std::max(ready, w.ready);
      submitted = std::max(submitted, w.submitted);
      last = std::max(last, w.end);
      result.cpu += w.cpu;
      result.participants.emplace_back(w.end - w.start, w.cpu);
      result.steps += w.steps;
      for (unsigned i = 0; i < result.events.size(); ++i)
        result.events[i] += w.events[i];
    }
    result.wall = last - first;
    result.gap = latest - first;
    result.setup = ready - first;
    result.remaining = last - submitted;
    if (library) {
      auto stats = library->stats();
      result.storage = stats.storage;
      result.boxes = stats.boxes;
      result.blocked = stats.blocked;
      result.bytes = stats.bytes;
      result.buffers = stats.buffers;
    } else {
      result.storage = Storage::native(*concurrent, allocated);
      result.bytes = result.storage.bytes;
      result.boost_api = "concurrent.insert_or_assign";
    }
    verify();
    return result;
  }
};
}  // namespace lab
