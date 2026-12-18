// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include "adapter.hpp"

namespace lab::slice {
void Options::validate() {
  check(job == "slice" && workers == 1, "slice requires job=slice workers=1");
  check(task == "read" || task == "assign" || task == "increment" || task == "mixed",
        "unknown slice task");
  check(start == "primed" || (task == "assign" && start == "reserved"),
        "a reserved start requires assignment");
  check(
      pattern == "periodic" || pattern == "random" || pattern == "clustered" || pattern == "phases",
      "unknown membership pattern");
  check(period && burst && reserve >= 100 && reserve <= 1000,
        "expect positive period and burst and reserve=100..1000");
  if (task != "read" && task != "mixed") {
    requests = entries;
    if (task == "increment")
      hit = 100;
  }
  check(order == "linear" || order == "shuffle", "unknown initial order");
  if (strategies.empty())
    strategies = available;
  fields =
      ",task,start,pattern,period,burst,reads,read_hits,hits,adjacent,duplicates,trace,oracle,"
      "initial_bytes,"
      "initial_capacity,minor_faults,preemptions";
}
void Options::help() const {
  std::cout << "slice job=slice workers=1 task=read|assign|increment|mixed\n"
            << "  entries=N requests=N domain=dense|wide|spaced|split_misses|far_misses\n"
            << "  value_bytes=0..8 seed=N hit=PERCENT burst=N\n"
            << "  pattern=random|periodic|clustered|phases period=N\n"
            << "  start=primed|reserved order=linear|shuffle reserve=PERCENT\n"
            << "  window=N probes=N strategies=" << available << " reps=N\n"
#if defined(__linux__)
            << "  pmu=0|1 cpus=CPU\n";
#else
            << "  unpinned single worker without hardware counters\n";
#endif
}

// Separate random streams isolate membership and identity.
static auto pattern(const Options& c, size_t n) {
  std::vector<uint8_t> member(n);
  auto hits = [&](size_t i) { return (i * c.hit + 50) / 100; };
  for (size_t i = 0; i < n; ++i)
    member[i] = hits(i + 1) != hits(i);
  if (c.pattern == "random")
    shuffle_rows(member, c.seed ^ 0x7567d217);
  if (c.pattern == "phases") {
    // Alternate regular and unpredictable periods without changing
    // the number of hits in either, including the final partial one.
    for (size_t first = c.period; first < n; first += size_t{2} * c.period) {
      auto block = std::span(member).subspan(first, std::min<size_t>(c.period, n - first));
      shuffle_rows(block, (c.seed ^ 0x7567d217) + first);
    }
  }
  if (c.pattern == "clustered") {
    for (size_t first = 0; first < n; first += c.period) {
      auto end = std::min(n, first + c.period);
      auto middle = first + hits(end) - hits(first);
      std::fill(member.begin() + first, member.begin() + middle, 1);
      std::fill(member.begin() + middle, member.begin() + end, 0);
    }
  }
  return member;
}

Input::Input(Options& opts)
    : c(opts),
      reserve((Word(c.entries) * c.reserve + 99) / 100),
      initial(c.task == "assign" ? (Word(c.entries) * c.hit + 50) / 100 : c.entries),
      keys(c.entries),
      values(c.entries),
      requests(c.requests),
      operands(c.requests),
      answers(c.requests, ~Word{}) {
  std::iota(keys.begin(), keys.end(), Word{});
  if (c.order == "shuffle")
    shuffle_rows(keys, c.seed ^ 0xda2984a3);
  for (size_t i = 0; i < keys.size(); ++i) {
    auto key = keys[i] = encode(c, keys[i]);
    // Leave room to increment. A zero answer unambiguously means absence.
    values[i] = (initial_value(c, key) >> 1) + 1;
  }
  contents = values;
  if (c.task == "mixed") {
    size_t i = 0;
    while (i < c.requests) {
      size_t add = std::min<size_t>(c.burst, c.requests - i);
      runs.push_back({Verb::increment, i, add});
      i += add;
      auto n = std::min<size_t>(3 * Word(c.burst), c.requests - i);
      if (n)
        runs.push_back({Verb::read, i, n});
      i += n;
      reads += n;
    }
    check(reads, "mixed task needs requests greater than burst");
  } else {
    auto op = c.task == "increment" ? Verb::increment : c.task == "read" ? Verb::read : Verb::set;
    if (op == Verb::read)
      reads = c.requests;
    runs.push_back({op, 0, c.requests});
  }
  auto member = pattern(c, c.task == "assign" ? c.entries : reads);
  std::mt19937_64 present(c.seed ^ 0x239cbd45), absent(c.seed ^ 0x3e611748),
      edit(c.seed ^ 0xc209dc58);
  size_t query = 0, existing = 0, fresh = initial;
  for (auto [verb, first, n] : runs) {
    for (size_t i = first; i < first + n; ++i) {
      if (verb == Verb::read) {
        if (member[query++]) {
          auto j = present() % c.entries;
          requests[i] = keys[j];
          answers[i] = contents[j];
          ++opts.hits;
        } else {
          requests[i] = encode(c, absent() % c.entries, true);
          answers[i] = 0;
        }
      } else if (verb == Verb::increment) {
        auto j = c.task == "mixed" ? edit() % c.entries : i;
        requests[i] = keys[j];
        ++contents[j];
      } else {
        // The same old and new key subsequences are interleaved in a
        // different order. Every assignment writes exactly once.
        auto j = member[i] ? existing++ : fresh++;
        requests[i] = keys[j];
        if (member[i])
          ++contents[j];
        operands[i] = contents[j];
        opts.hits += member[i];
      }
    }
  }
  auto fold = [](Word h, Word x) { return (h ^ x) * 0x9e3779b185ebca87ull; };
  for (size_t i = 0; i < c.entries; ++i) {
    opts.trace = fold(fold(opts.trace, keys[i]), values[i]);
    oracle = fold(oracle, contents[i]);
  }
  for (auto [verb, first, n] : runs) {
    opts.trace = fold(fold(opts.trace, unsigned(verb)), n);
    for (size_t i = first; i < first + n; ++i) {
      opts.trace = fold(fold(opts.trace, requests[i]), operands[i]);
      oracle = fold(oracle, answers[i]);
      opts.adjacent += i && requests[i] == requests[i - 1];
    }
  }
  std::array<Word, 256> wave;
  for (size_t i = 0; i < c.requests; i += wave.size()) {
    size_t n = std::min(wave.size(), c.requests - i);
    std::copy_n(requests.begin() + i, n, wave.begin());
    auto end = wave.begin() + n;
    std::sort(wave.begin(), end);
    opts.duplicates += end - std::unique(wave.begin(), end);
  }
}

void Input::touch() const {
  auto pages = [](const std::vector<Word>& v) {
    const volatile Word* p = v.data();
    for (size_t i = 0; i < v.size(); i += 4096 / sizeof(Word))
      (void)p[i];
  };
  if (c.task == "assign")
    pages(operands);
  pages(requests);
}
}  // namespace lab::slice
