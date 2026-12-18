// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "application.hpp"

namespace lab {
// Edges refer to external vertex identifiers. An index maps those names
// to the rows of an adjacency list. The dense edge list is used only
// to establish the reference distances before any timed traversal.
struct Traversal {
  Workload c;
  ReadIndexes indexes;
  std::vector<unsigned> offsets, expected;
  std::vector<Word> edges;
  unsigned source = 0, levels = 0, peak = 0, reached = 0;

  // Make a directed graph. Preserve the order, loops and multiplicity
  // of edges within a row, including vertices with no outgoing edges.
  std::vector<Word> graph(std::vector<unsigned>& dense) {
    std::vector<Word> from, to;
    if (c.dataset == "demo") {
      constexpr unsigned n = 65537;
      for (unsigned i = 0; i < n; ++i) {
        auto degree = i ? 1 + scramble(i) % 7 : 1031;
        for (unsigned j = 0; j < degree; ++j) {
          from.push_back(i);
          to.push_back(j ? scramble(Word(i) * n + j) % n : (i + 1) % n);
        }
      }
    } else {
      from = column("IKEA_HT_TRAIN");
      to = column("IKEA_HT_TEST");
    }
    check(!from.empty() && from.size() == to.size() && from.size() < UINT32_MAX / 2,
          "expected matching source and target columns");
    boost::unordered_flat_map<Word, unsigned> rows;
    auto id = [&](Word key) { return rows.try_emplace(key, unsigned(rows.size())).first->second; };
    std::vector<unsigned> origins, targets;
    origins.reserve(from.size());
    targets.reserve(to.size());
    for (size_t j = 0; j < from.size(); ++j) {
      origins.push_back(id(from[j]));
      targets.push_back(id(to[j]));
    }
    c.entries = unsigned(rows.size());
    std::vector<Word> names(c.entries);
    for (auto [key, i] : rows)
      names[i] = c.labels == "mixed" ? scramble(key ^ c.seed) : key;
    offsets.resize(c.entries + 1);
    for (auto i : origins)
      ++offsets[i + 1];
    if (c.root == "sample")
      source = origins[scramble(c.seed) % origins.size()];
    else
      source = unsigned(std::max_element(offsets.begin() + 1, offsets.end()) - offsets.begin() - 1);
    std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
    auto pos = offsets;
    edges.resize(from.size());
    dense.resize(from.size());
    for (size_t j = 0; j < from.size(); ++j) {
      auto location = pos[origins[j]]++;
      dense[location] = targets[j];
      edges[location] = names[targets[j]];
    }
    return names;
  }
  void reference(const std::vector<unsigned>& dense) {
    // Zero denotes unreachable. The source has distance zero encoded as one.
    std::vector<unsigned> queue{source};
    expected.resize(c.entries);
    expected[source] = 1;
    c.requests = 0;
    c.trace = scramble(Word(source) + 1);
    for (unsigned lo = 0; lo < queue.size() && (!c.hops || levels < c.hops); ++levels) {
      auto end = unsigned(queue.size());
      peak = std::max(peak, end - lo);
      while (lo < end) {
        auto vertex = queue[lo++];
        for (auto j = offsets[vertex]; j < offsets[vertex + 1]; ++j) {
          ++c.requests;
          c.trace = scramble(c.trace ^ edges[j]);
          auto row = dense[j];
          if (!expected[row]) {
            expected[row] = levels + 2;
            queue.push_back(row);
          }
        }
      }
    }
    c.hits = c.requests;
    reached = unsigned(queue.size());
    check(c.requests > 0, "source has no outgoing edges");
    c.fields = ",dataset,labels,root,hops,start_row,levels,reached,peak_frontier,edges";
    std::ostringstream result;
    result << ',' << c.dataset << ',' << c.labels << ',' << c.root << ',' << c.hops << ',' << source
           << ',' << levels << ',' << reached << ',' << peak << ',' << dense.size();
    c.outcomes = result.str();
  }
  explicit Traversal(Workload options) : c(std::move(options)) {
    std::vector<unsigned> dense;
    auto names = graph(dense);
    reference(dense);
    std::vector<Word> values(c.entries), keys(c.entries);
    std::iota(values.begin(), values.end(), 1);
    shuffle_rows(values, c.seed);
    for (unsigned i = 0; i < c.entries; ++i) {
      keys[i] = names[values[i] - 1];
      c.trace = scramble(c.trace ^ keys[i]);
    }
    indexes.build(c, keys, values);
  }

  struct alignas(64) Stream {
    std::vector<Word> keys, rows;
    size_t probes = 0;
  };
  struct alignas(64) Frontier {
    std::vector<unsigned> rows;
  };

  template <class Lookup>
  Timing traverse(bool owner, Lookup lookup) {
    std::vector<Stream> streams(c.workers);
    std::vector<Frontier> front(c.workers), next(c.workers);
    std::vector<unsigned> distance(c.entries);
    std::vector<Word> seen((size_t(c.entries) + 63) / 64);
    front[0].rows.push_back(source);
    unsigned count = 1, level = 0;
    // At a level boundary every worker has received its replies, even a
    // worker with no input. Flip the per-worker lists without a serial copy.
    std::barrier advance(c.workers, [&]() noexcept {
      ++level;
      front.swap(next);
      count = 0;
      for (auto& part : front)
        count += unsigned(part.rows.size());
      if (owner && count && (!c.hops || level < c.hops))
        indexes.mutable_index->start();
    });
    std::barrier start(c.workers, [&]() noexcept {
      distance[source] = 1;
      seen[source / 64] = Word{1} << (source % 64);
    });
    auto t = measure(c, [&](unsigned w) {
      auto clear = [&](auto& vec) {
        std::fill(vec.begin() + vec.size() * w / c.workers,
                  vec.begin() + vec.size() * (w + 1) / c.workers, 0);
      };
      clear(seen);
      clear(distance);
      start.arrive_and_wait();
      auto& stream = streams[w];
      while (count && (!c.hops || level < c.hops)) {
        auto& pending = next[w].rows;
        pending.clear();
        auto discover = [&](unsigned row) {
          Word bit = Word{1} << (row % 64);
          auto& block = seen[row / 64];
          if (c.workers == 1) {
            if (block & bit)
              return;
            block |= bit;
          } else {
            // The first claimant is the only writer of this vertex's
            // distance. Publication to the next level uses the barrier.
            std::atomic_ref<Word> field(block);
            if ((field.load(std::memory_order_relaxed) & bit) ||
                (field.fetch_or(bit, std::memory_order_relaxed) & bit))
              return;
          }
          distance[row] = level + 2;
          pending.push_back(row);
        };
        stream.keys.clear();
        // Slice the concatenated frontier. The team always visits the
        // same vertices at each depth. Which worker wins a tie can vary.
        size_t begin = Word(count) * w / c.workers, end = Word(count) * (w + 1) / c.workers,
               offset = 0;
        for (auto& part : front) {
          auto stop = offset + part.rows.size();
          for (auto j = std::max(begin, offset); j < std::min(end, stop); ++j) {
            auto row = part.rows[j - offset], first = offsets[row], last = offsets[row + 1];
            stream.probes += last - first;
            stream.keys.insert(stream.keys.end(), edges.begin() + first, edges.begin() + last);
          }
          offset = stop;
        }
        // One completion boundary per frontier. Service the team even
        // when our own portion is empty or entirely sinks.
        auto n = stream.keys.size();
        if (stream.rows.size() < n)
          stream.rows.resize(n);
        lookup(w, stream.keys, stream.rows.data());
        for (size_t i = 0; i < n; ++i) {
          auto id = stream.rows[i];
          if (!id || id > c.entries)
            std::abort();
          discover(unsigned(id - 1));
        }
        advance.arrive_and_wait();
      }
    });
    size_t probes = 0;
    t.scratch = distance.capacity() * sizeof(unsigned) + seen.capacity() * sizeof(Word);
    for (unsigned w = 0; w < c.workers; ++w) {
      probes += streams[w].probes;
      t.scratch += (streams[w].keys.capacity() + streams[w].rows.capacity()) * sizeof(Word) +
                   (front[w].rows.capacity() + next[w].rows.capacity()) * sizeof(unsigned);
    }
    check(probes == c.requests && level == levels && distance == expected,
          "incorrect traversal distances, edge count or levels");
    return t;
  }
  void trial(const std::string& path, unsigned rep, unsigned position) {
    auto t = indexes.read(c, path, [&](auto lookup) { return traverse(path == "ikeaht", lookup); });
    t.bytes += edges.capacity() * sizeof(Word) + offsets.capacity() * sizeof(unsigned);
    report(c, rep, position, path, t);
  }
};
}  // namespace lab
