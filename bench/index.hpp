// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// What a map must do to take part in a measurement. Each participant is
// compiled in its own file, so its caller can inline the whole loop.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace bench {
using Word = std::uint64_t;
using Pairs = std::vector<std::pair<Word, Word>>;
enum class Verb { get, add, set, erase, mixed };

inline void check(bool good, const char* why) {
  if (!good)
    throw std::runtime_error(why);
}

// One worker's requests, in the order it submits them.
struct Work {
  Verb verb = Verb::get;
  bool present = false;       // The caller knows that every key is live.
  std::size_t window = 4096;  // Keys handed over in one call.
  std::vector<Word> keys;
  std::vector<Word> values;                // Operands, for set.
  std::vector<Word> out;                   // Answers by position, zero for a missing key.
  std::function<void(std::size_t)> watch;  // Runs whenever the caller has control.

  void tick(std::size_t rows) const {
    if (watch)
      watch(rows);
  }
  // Mixed work adds to one window in four and reads the other three.
  bool adds(std::size_t first) const { return first / window % 4 == 0; }
  template <class F>
  void each(std::size_t least, F use) const {
    const auto step = std::max(least, window), n = keys.size();
    for (std::size_t i = 0; i < n; i += step) {
      auto count = std::min(step, n - i);
      use(i, count);
      tick(i + count);
    }
  }
};

struct Index {
  virtual ~Index() = default;
  // Every worker calls these together, each with its own work.
  virtual void apply(unsigned worker, Work& work) = 0;
  virtual void settle(unsigned, const Work&) {}
  virtual void scan(unsigned worker, Pairs& output) = 0;
  // One worker calls these while the others wait.
  virtual void freeze() {}
  virtual std::size_t size() = 0;
  virtual std::size_t bytes() = 0;
};

// Hold n workers until all arrive. The last runs a step before release.
class Gate {
  const unsigned n;
  alignas(64) std::atomic<unsigned> arrived{0};
  alignas(64) std::atomic<unsigned> turn{0};

 public:
  explicit Gate(unsigned workers) : n(workers) {}
  template <class F>
  void operator()(F step) {
    auto now = turn.load(std::memory_order_relaxed);
    if (arrived.fetch_add(1, std::memory_order_acq_rel) + 1 == n) {
      step();
      arrived.store(0, std::memory_order_relaxed);
      turn.store(now + 1, std::memory_order_release);
    } else
      for (unsigned spin = 0; turn.load(std::memory_order_acquire) == now;)
        if (++spin % 4096 == 0)
          std::this_thread::yield();
  }
  void operator()() {
    (*this)([] {});
  }
};

struct Shape {
  std::size_t reserve;
  unsigned workers;
  Word seed;
  bool reads;  // Every request timed is a read.
};
std::unique_ptr<Index> ikeaht(const Shape&);
std::unique_ptr<Index> boost(const Shape&);
}  // namespace bench
