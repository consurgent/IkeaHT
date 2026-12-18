// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "application.hpp"
#include "selection.hpp"

namespace lab {
// Selection, foreign-key lookup and reduction. The join consumes a hit
// count and an unsigned sum, so it needs no ordered result materialization.
struct Join {
  Workload c;
  ReadIndexes indexes;
  using Pair = std::pair<Word, Word>;
  struct alignas(64) Stream {
    std::vector<Word> input;
    std::vector<uint8_t> selected;
    Total expected, observed;
  };
  std::vector<Stream> streams;
  explicit Join(Workload workload) : c(workload), streams(c.workers) {
    c.pin(0);
    std::vector<Pair> dimension;
    std::vector<Word> facts;
    if (c.dataset == "demo") {
      for (unsigned j = 0; j < 197312; ++j)
        dimension.emplace_back(3 * j + 7, j + 1);
      for (size_t i = 0; i < c.requests; ++i)
        facts.push_back(3 * (scramble(c.seed + i / 4) % 220391) + 7);
    } else {
      auto pairs = column("IKEA_HT_TRAIN");
      check(pairs.size() % 2 == 0 && pairs.size() / 2 <= UINT32_MAX,
            "expected interleaved uint64 keys and values");
      for (size_t i = 0; i < pairs.size(); i += 2)
        dimension.emplace_back(pairs[i], pairs[i + 1]);
      facts = column("IKEA_HT_TEST");
    }
    check(facts.size() >= c.requests, "insufficient fact rows");
    auto label = [&](Word k) { return c.labels == "mixed" ? scramble(k ^ c.seed) : k; };
    for (auto& p : dimension)
      p.first = label(p.first);
    c.entries = dimension.size();
    std::sort(dimension.begin(), dimension.end());
    for (size_t i = 0; i < dimension.size(); ++i)
      check(dimension[i].second && (!i || dimension[i - 1].first != dimension[i].first),
            "join requires unique keys and nonzero payloads");
    std::mt19937_64 rng(c.seed);
    std::vector<std::pair<Word, uint8_t>> rows;
    auto offset = scramble(c.seed) % facts.size();
    for (size_t i = 0; i < c.requests; ++i)
      rows.emplace_back(label(facts[(offset + i) % facts.size()]), rng() % 100 < c.select);
    if (c.order == "sorted")
      std::stable_sort(rows.begin(), rows.end(), [](auto a, auto b) { return a.first < b.first; });
    if (c.order == "shuffle")
      shuffle_rows(rows, c.seed ^ 0xf82e7829);
    size_t selected = 0;
    Word sum = 0;
    for (unsigned w = 0; w < c.workers; ++w) {
      auto& s = streams[w];
      std::vector<Word> active;
      for (size_t i = rows.size() * w / c.workers; i < rows.size() * (w + 1) / c.workers; ++i) {
        auto [key, take] = rows[i];
        s.input.push_back(key);
        if (c.select != 100)
          s.selected.push_back(take);
        c.trace = (c.trace ^ key) * 0x9E3779B185EBCA87ull + take;
        if (!take)
          continue;
        active.push_back(key);
        auto it = std::lower_bound(dimension.begin(), dimension.end(), Pair(key, 0));
        if (it != dimension.end() && it->first == key)
          s.expected.add(it->second);
      }
      repetitions(c, active);
      selected += active.size();
      if (c.submission == "prepared") {
        // A ceiling for every participant. The trace and denominator
        // still describe the original event stream.
        s.input = std::move(active);
        s.selected.clear();
      }
      c.hits += s.expected.hits;
      sum += s.expected.sum;
    }
    c.fields = ",dataset,labels,select,selected,sum,submission";
    std::ostringstream result;
    result << ',' << c.dataset << ',' << c.labels << ',' << c.select << ',' << selected << ','
           << sum << ',' << c.submission;
    c.outcomes = result.str();
    std::vector<Word> keys(c.entries), values(c.entries);
    rng.seed(c.seed);
    for (size_t i = 0; i < dimension.size(); ++i) {
      size_t j = rng() % (i + 1);
      keys[i] = keys[j];
      values[i] = values[j];
      keys[j] = dimension[i].first;
      values[j] = dimension[i].second;
    }
    indexes.build(c, keys, values);
  }
  template <class Kernel>
  Timing probe(Kernel kernel) {
    return measure(c, [&](unsigned w) {
      auto& s = streams[w];
      auto window = c.submission == "queued" ? 1u : c.window;
      s.observed = kernel(w, Selection{s.input, s.selected, window, c.submission == "buffered"});
    });
  }
  void trial(const std::string& path, unsigned rep, unsigned position) {
    Timing t;
    if (path == "ikeaht" || path == "frozen") {
      t = indexes.owners(path, [&](Library& index) {
        return probe([&](unsigned w, Selection x) { return index.join(w, x); });
      });
    } else if (path == "boost_cvisit") {
      // Missing keys contribute nothing to either reduction. Submit the
      // same windows as the deferred callers, including gather and tail.
      t = probe([&](unsigned, Selection x) {
        Total a;
        auto add = [&](const auto& p) { a.add(p.second); };
        auto visit = [&](const auto& keys) {
          if constexpr (requires { keys.begin(); })
            indexes.concurrent->cvisit(keys.begin(), keys.end(), add);
          else
            indexes.concurrent->cvisit(keys, add);
        };
        x.submit(visit);
        return a;
      });
    } else {
      const auto& index = indexes.flat(path);
      t = probe([&](unsigned, Selection x) {
        Total a;
        x.each([&](Word key) {
          auto it = index.find(key);
          if (it != index.end())
            a.add(it->second);
        });
        return a;
      });
    }
    for (auto& s : streams) {
      check(s.observed == s.expected, "join hit count or sum differs");
      if (c.submission == "buffered" &&
          (path == "ikeaht" || path == "frozen" || path == "boost_cvisit"))
        t.buffers += sizeof(Word) * std::min<size_t>(c.window, s.input.size());
    }
    indexes.account(path, t,
                    c.submission != "queued" && (c.window > 1 || c.submission == "buffered"));
    report(c, rep, position, path, t);
  }
};
}  // namespace lab
