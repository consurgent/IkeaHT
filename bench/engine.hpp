// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace lab {
using Word = std::uint64_t;
struct Selection;
struct Total;
using Counts = std::vector<std::pair<Word, Word>>;
struct Storage {
  Word bytes = 0, ctrl = 0, overflow = 0, spills = 0;
  Word capacity = 0, source = 0;
  int key_bytes = -1, value_bytes = -1;

  static Storage describe(const auto& s) {
    return {s.storage_bytes, s.ctrl_bytes,     s.overflow_bytes, s.overflow_entries,
            s.capacity,      s.source_entries, int(s.key_bytes), int(s.value_bytes)};
  }
  static Storage native(const auto& map, size_t allocated) {
    return {.bytes = sizeof(map) + allocated, .capacity = map.bucket_count()};
  }
};
// Keep each typed public caller in a separate translation unit.
struct Library {
  enum class Job { lookup, count, build };
  struct Data;
  std::unique_ptr<Data> data;
  struct Stats {
    Word bytes, buffers, boxes, blocked, entries, retired;
    Storage storage;
    Word avoided = 0, observations = 0, reconstruction = 0;
  };
  Library(Word seed, unsigned workers, std::size_t reserve, unsigned capacity, unsigned credits,
          unsigned probes);
  ~Library();
  unsigned workers() const;
  bool freeze();
  void start();
  Total join(unsigned worker, Selection column);
  void enumerate(unsigned worker, Counts& output);
  void run(Job job, unsigned worker, std::span<const Word> input, std::span<const Word> values,
           Word* output, unsigned window);
  Stats stats() const;
  std::size_t settle(unsigned worker);
};
}  // namespace lab
