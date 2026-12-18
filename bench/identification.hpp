// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <map>

#include "application.hpp"
#include "grams.hpp"

namespace lab::text {
inline std::string input(const Workload& c, const char* role, size_t count, Word seed) {
  size_t width = c.record_bytes;
  std::string bytes(width * count, ' ');
  if (c.dataset == "demo") {
    // A small generated fixture exercises folded case, punctuation and ties.
    constexpr std::string_view words[] = {"One",  "road", "tree", "room", "sun",   "road",
                                          "West", "in",   "the",  "City", "there", "a",
                                          "for",  "time", "rare", "by",   "ten",   "1900"};
    for (size_t i = 0; i < bytes.size();) {
      auto r = scramble(i + scramble(seed));
      auto w = words[r % std::size(words)];
      i += w.copy(bytes.data() + i, bytes.size() - i);
      if (i < bytes.size())
        bytes[i++] = "   .,'-"[(r >> 32) % 7];
    }
    return bytes;
  }
  auto name = std::getenv(role);
  if (!name)
    throw std::invalid_argument(std::string("missing file for ") + role);
  std::ifstream file(name, std::ios::binary | std::ios::ate);
  auto size = file.tellg();
  check(size >= 0 && size_t(size) / width >= count, "insufficient complete records in file");
  size_t total = size_t(size) / width, start = scramble(seed) % total;
  size_t part = std::min(total - start, count) * width;
  file.seekg(start * width);
  file.read(bytes.data(), part);
  file.seekg(0);
  file.read(bytes.data() + part, bytes.size() - part);
  check(file.good(), "input read error");
  return bytes;
}

struct Votes {
  std::vector<unsigned> scores, touched;
  explicit Votes(unsigned documents) : scores(documents + 2) { touched.reserve(documents); }
  unsigned decide(Keys labels, unsigned support) {
    for (auto id : labels)
      if (id > 1 && id < scores.size() && !scores[id]++)
        touched.push_back(id);
    unsigned best = 0, winner = 0;
    for (auto id : touched) {
      auto score = std::exchange(scores[id], 0);
      if (score >= best) {
        winner = score == best ? 0 : id;
        best = score;
      }
    }
    touched.clear();
    return 100ull * best >= support * labels.size() ? winner : 0;
  }
};

// Independent reference scorer. Never award a vote for ambiguous matches.
inline unsigned winner(Keys labels, unsigned support) {
  std::map<Word, unsigned> scores;
  for (auto id : labels)
    if (id > 1)
      ++scores[id];
  auto best = std::max_element(scores.begin(), scores.end(),
                               [](auto& a, auto& b) { return a.second < b.second; });
  if (best == scores.end() || best->second * 100ull < labels.size() * support)
    return 0;
  for (auto& [id, count] : scores)
    if (id != best->first && count == best->second)
      return 0;
  return best->first;
}

struct Identification {
  Workload c;
  const unsigned length;
  ReadIndexes indexes;
  struct Stream {
    std::string query;
    std::vector<Word> input, expected, output;
    std::vector<unsigned> expected_winners, winners;
    Votes votes;
    Stream(unsigned documents) : votes(documents) {}
  };
  std::vector<Stream> streams;
  explicit Identification(Workload workload)
      : c(workload), length(c.record_bytes - text::length + 1) {
    c.pin(0);
    auto train = input(c, "IKEA_HT_TRAIN", c.documents, c.seed);
    std::vector<std::pair<Word, unsigned>> dict;
    dict.reserve(Word(c.documents) * length);
    for (unsigned i = 0; i < c.documents; ++i) {
      auto grams =
          Grams(std::string_view(train).substr(size_t(i) * c.record_bytes, c.record_bytes));
      while (grams.remaining())
        dict.emplace_back(grams.next(), i + 2);
    }
    // A missing gram maps to zero. A gram shared between documents has
    // value one. Otherwise the value identifies the training document.
    std::sort(dict.begin(), dict.end());
    size_t n = 0;
    for (auto p : dict) {
      if (!n || p.first != dict[n - 1].first)
        dict[n++] = p;
      else if (dict[n - 1].second != p.second)
        dict[n - 1].second = 1;
    }
    dict.resize(n);
    c.entries = n;
    std::vector<Word> keys(n), values(n);
    std::mt19937_64 rng(c.seed);
    for (size_t i = 0; i < n; ++i) {
      size_t j = rng() % (i + 1);
      keys[i] = keys[j];
      values[i] = values[j];
      keys[j] = dict[i].first;
      values[j] = dict[i].second;
    }
    bool excerpt = c.source == "excerpt";
    auto heldout = excerpt ? std::string{} : input(c, "IKEA_HT_TEST", c.passages, c.seed + 1);
    auto offset = scramble(c.seed + 2) % c.documents;
    size_t assigned = 0, identified = 0, voting = 0;
    for (unsigned w = 0; w < c.workers; ++w) {
      auto& s = streams.emplace_back(c.documents);
      size_t first = Word(c.passages) * w / c.workers, end = Word(c.passages) * (w + 1) / c.workers;
      s.query.reserve((end - first) * c.record_bytes);
      s.expected.reserve((end - first) * length);
      s.input.reserve((end - first) * length);
      for (size_t i = first; i < end; ++i) {
        auto id = (i + offset) % c.documents;
        auto& bytes = excerpt ? train : heldout;
        auto record = bytes.substr((excerpt ? id : i) * c.record_bytes, c.record_bytes);
        if (c.noise)
          for (char& b : record)
            if (rng() % 100 < c.noise)
              b = '?';
        s.query += record;
        Grams grams(record);
        while (grams.remaining()) {
          auto k = grams.next();
          auto it = std::lower_bound(dict.begin(), dict.end(), std::pair(k, 0u));
          Word answer = it != dict.end() && it->first == k ? it->second : 0;
          c.hits += answer != 0;
          voting += answer > 1;
          c.trace = (c.trace ^ k) * 0x9E3779B185EBCA87ull + answer;
          s.input.push_back(k);
          s.expected.push_back(answer);
        }
        auto decision = winner(Keys(s.expected).last(length), c.support);
        s.expected_winners.push_back(decision);
        assigned += decision != 0;
        identified += excerpt && decision == id + 2;
      }
      repetitions(c, s.input);
      s.output.resize(s.expected.size());
      s.winners.resize(end - first);
    }
    c.fields =
        ",documents,passages,record_bytes,noise,support,dataset,source,normalize,assigned,"
        "identified,voting";
    std::ostringstream result;
    result << ',' << c.documents << ',' << c.passages << ',' << c.record_bytes << ',' << c.noise
           << ',' << c.support << ',' << c.dataset << ',' << c.source << ',' << c.normalize << ','
           << assigned << ',' << identified << ',' << voting;
    c.outcomes = result.str();
    indexes.build(c, keys, values);
  }
  void trial(const std::string& path, unsigned rep, unsigned position) {
    for (auto& s : streams) {
      std::fill(s.output.begin(), s.output.end(), UINT64_MAX);
      std::fill(s.winners.begin(), s.winners.end(), UINT32_MAX);
    }
    auto execute = [&](auto lookup) {
      return measure(c, [&](unsigned w) {
        auto& s = streams[w];
        if (c.normalize == "during") {
          std::string_view query = s.query;
          for (size_t i = 0; i < s.input.size(); i += length) {
            Grams(query.substr(0, c.record_bytes)).take(std::span(s.input).subspan(i, length));
            query.remove_prefix(c.record_bytes);
          }
        }
        lookup(w, s.input, s.output.data());
        for (size_t i = 0; i < s.winners.size(); ++i)
          s.winners[i] = s.votes.decide(Keys(s.output).subspan(i * length, length), c.support);
      });
    };
    auto t = indexes.read(c, path, execute);
    for (auto& s : streams)
      check(s.output == s.expected && s.winners == s.expected_winners,
            "incorrect gram or identification result");
    report(c, rep, position, path, t);
  }
};
}  // namespace lab::text
