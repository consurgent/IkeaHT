// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// A participant supplies one phase adapter. Its implementation can inline
// submission, lookup and delivery across the entire operator.
#pragma once

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

#include <limits>
#include <span>
#include <string>
#include <string_view>

#include "../case.hpp"

namespace lab::slice {
struct Options : Config {
  Options() {
    job = "slice";
    workers = 1;
  }
  std::string available;
  std::string task = "read", start = "primed", pattern = "random";
  unsigned period = 2048, burst = 64;
  void option(const std::string& k, const std::string& v, auto number) {
    if (k == "task")
      task = v;
    else if (k == "start")
      start = v;
    else if (k == "pattern")
      pattern = v;
    else if (k == "period")
      period = number();
    else if (k == "burst")
      burst = number();
    else
      throw std::invalid_argument(k + "=" + v);
  }
  void validate();
  void help() const;
};

enum class Verb : unsigned { read, increment, set };
struct Run {
  Verb verb;
  size_t first, length;
};

struct Input {
  const Options& c;
  size_t reserve;
  size_t initial;
  // Initial population, ordered calls and two independent postconditions.
  std::vector<Word> keys, values, requests, operands;
  std::vector<Run> runs;
  std::vector<Word> answers, contents;
  Word oracle = 0, reads = 0;
  explicit Input(Options&);
  void touch() const;
  size_t prime() const { return c.start == "primed" ? keys.size() : initial; }
  Keys remove() const { return Keys(keys).subspan(initial, prime() - initial); }
  Keys keys_for(Run r) const { return Keys(requests).subspan(r.first, r.length); }
  void submit(auto& binding, Keys column) const {
    if (c.window == 1) {
      for (auto key : column)
        binding(key);
    } else {
      for (size_t i = 0; i < column.size(); i += c.window)
        binding(column.subspan(i, std::min<size_t>(c.window, column.size() - i)));
    }
  }
  void assign(auto binding) const {
    if (c.window == 1) {
      for (size_t i = 0; i < requests.size(); ++i)
        binding(requests[i], operands[i]);
    } else {
      for (size_t i = 0; i < requests.size(); i += c.window) {
        auto n = std::min<size_t>(c.window, requests.size() - i);
        binding(Keys(requests).subspan(i, n), Keys(operands).subspan(i, n));
      }
    }
  }
};

struct Footprint {
  Word allocated = 0;
  Storage storage;
  size_t entries = 0;
};

struct Trial {
  const Input& input;
  std::vector<Word> output, actual;
  Footprint before, after;
  Timing t;
  explicit Trial(const Input& w)
      : input(w), output(w.requests.size(), ~Word{}), actual(w.keys.size(), ~Word{}) {}
  template <class Client, class... Args>
  void measure(Args&&... args) {
    Counters pmu;
    if (input.c.pmu)
      pmu.open();
    auto begin = clock_ns();
    Client store(input, std::forward<Args>(args)...);
    store.settle();
    t.setup = clock_ns() - begin;
    before = store.state();
    check(before.entries == input.initial, "incorrect initial population");

    // Keep primer and solution outside the interval. Require the caller
    // to return all indexed results and settle every remaining edit.
    input.touch();
#if !defined(_WIN32)
    rusage a{}, b{};
#if defined(__linux__)
    constexpr auto scope = RUSAGE_THREAD;
#else
    // Darwin reports faults and preemptions for the process. Keep
    // thread CPU time separate from process faults and preemptions.
    constexpr auto scope = RUSAGE_SELF;
#endif
    check(!getrusage(scope, &a), "could not read initial resource usage");
#endif
    if (input.c.pmu)
      pmu.start();
    auto cpu = thread_cpu_ns();
    auto start = clock_ns();
    store.apply(input, output);
    auto complete = clock_ns();
    t.steps = store.settle();
    auto done = clock_ns();
    t.cpu = thread_cpu_ns() - cpu;
    if (input.c.pmu)
      t.events = pmu.stop();
#if !defined(_WIN32)
    check(!getrusage(scope, &b), "could not read final resource usage");
    t.faults = b.ru_minflt - a.ru_minflt;
    t.preemptions = b.ru_nivcsw - a.ru_nivcsw;
#endif
    t.wall = t.launch = done - start;
    t.remaining = done - complete;
    t.participants.emplace_back(t.wall, t.cpu);

    after = store.state();
    t.bytes = after.allocated;
    t.storage = after.storage;
    check(output == input.answers, "incorrect indexed answers");
    check(after.entries == input.keys.size(), "incorrect final population");
    store.readback(input.keys, actual);
    check(actual == input.contents, "incorrect final values");
  }
};

struct Participant {
  std::string_view name;
  void (*measure)(Trial&);
};
void ikeaht(Trial&);
void flat_map(Trial&);
int run(int argc, char** argv, std::span<const Participant>);
}  // namespace lab::slice
