// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// Measure one map on one workload with one seed in one process.
// Fresh processes are the unit of evidence. Where the system places a
// table's pages can move its time by 20%, and repeating a request
// stream inside one process cannot reveal that. The median of a few
// passes only guards against another program borrowing a core.
#include <chrono>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <numeric>
#include <random>
#include <string>
#include <unordered_map>
#if defined(__linux__)
#include <malloc.h>
#include <sched.h>
#endif

#include "index.hpp"

namespace bench {
namespace {
struct Cell {
  std::string map = "ikeaht", op = "get", keys = "wide", order = "shuffle", member = "random", cpus;
  unsigned entries = 1 << 20, rows = 1 << 20, workers = 1, window = 4096, hit = 100, hot = 0,
           value = 2, reserve = 100, frozen = 0, trace = 0, seed = 1;
  Verb verb;
  bool walk, build, group;
  std::vector<Word> column;  // Recorded keys, one for each event.

  // Settings are written name=value. The keys can also be a path to a
  // file of 64-bit integers.
  Cell(int argc, char** argv) {
    const std::map<std::string, std::string*> words{{"map", &map},       {"op", &op},
                                                    {"keys", &keys},     {"order", &order},
                                                    {"member", &member}, {"cpus", &cpus}};
    const std::map<std::string, unsigned*> numbers{
        {"entries", &entries}, {"rows", &rows},   {"workers", &workers}, {"window", &window},
        {"hit", &hit},         {"hot", &hot},     {"value", &value},     {"reserve", &reserve},
        {"frozen", &frozen},   {"trace", &trace}, {"seed", &seed}};
    for (int i = 1; i < argc; ++i) {
      const std::string text = argv[i], name = text.substr(0, text.find('='));
      const auto rest = text.substr(std::min(text.size(), name.size() + 1));
      if (words.count(name))
        *words.at(name) = rest;
      else
        *numbers.at(name) = unsigned(std::stoul(rest));
    }
    verb = std::map<std::string, Verb>{{"get", Verb::get},     {"walk", Verb::get},
                                       {"add", Verb::add},     {"group", Verb::add},
                                       {"set", Verb::set},     {"build", Verb::set},
                                       {"erase", Verb::erase}, {"mixed", Verb::mixed}}
               .at(op);
    walk = op == "walk", build = op == "build", group = op == "group";
    check(entries && rows && workers && window && hit <= 100 && hot <= 100 && value <= 8,
          "a setting is out of range");
    check(!frozen || verb == Verb::get, "a frozen table only reads");
    if (keys.find('/') != std::string::npos) {
      std::ifstream in(keys, std::ios::binary | std::ios::ate);
      check(in && in.tellg() >= 8 && group, "a file of keys needs op=group and something to read");
      column.resize(entries = unsigned(in.tellg() / 8));
      in.seekg(0).read(reinterpret_cast<char*>(column.data()), std::streamsize(entries) * 8);
      std::rotate(column.begin(), column.begin() + seed * 7919ull % entries, column.end());
    }
  }
  // These start from an empty table and time its whole life.
  bool fresh() const { return build || group; }
  bool inserts() const {
    return (verb == Verb::add || verb == Verb::set) && (fresh() || hit < 100);
  }
  // Each changes the population, so a second round needs a new table.
  bool once() const { return inserts() || verb == Verb::erase; }
};

struct Input {
  const Cell& c;
  std::mt19937_64 random;
  std::size_t live, total;           // Keys present at the start, and ever.
  std::vector<Word> keys, contents;  // By insertion order. A missing key holds zero.
  std::vector<Work> prime, work;
  std::vector<std::vector<Word>> answers;

  // SplitMix64's finalizer keeps distinct numbers distinct.
  static Word mix(Word z) {
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }
  // Key number i, or one that is never inserted. No key is zero.
  Word name(Word i, bool absent = false) const {
    ++i;
    if (c.keys == "wide")
      return mix((2 * i + absent) ^ Word(c.seed) << 40);
    if (c.keys == "near")
      return 2 * i + (absent ^ (i >> 1 & 1));
    if (c.keys == "far")
      return i | Word(absent) << 62;
    if (c.keys == "pair")
      return (i % 1000) << 32 | (i / 1000 + absent * (total / 1000 + 1));
    check(c.keys == "dense", "keys are wide, near, far, pair or dense");
    return i + absent * total;
  }
  template <class Rows>
  void shuffle(Rows& rows) {
    for (auto n = rows.size(); n > 1; --n)
      std::swap(rows[n - 1], rows[random() % n]);
  }
  // Positions in the order that requests or insertions visit them.
  std::vector<std::uint32_t> visits(std::size_t n) {
    std::vector<std::uint32_t> v(n);
    std::iota(v.begin(), v.end(), 0u);
    check(c.order == "shuffle" || c.order == "linear", "order is shuffle or linear");
    if (c.order == "shuffle")
      shuffle(v);
    return v;
  }
  // Exactly hit percent are members, however they are arranged.
  std::vector<std::uint8_t> members(std::size_t n) {
    std::vector<std::uint8_t> v(n);
    for (std::size_t i = 0; i < n; ++i)
      v[i] = ((i + 1) * c.hit + 50) / 100 != (i * c.hit + 50) / 100;
    if (c.member == "random")
      shuffle(v);
    else if (c.member == "runs")
      for (std::size_t i = 0; i < n; i += 1000)
        std::sort(v.begin() + i, v.begin() + std::min(n, i + 1000));
    else
      check(c.member == "regular", "member is random, runs or regular");
    return v;
  }

  explicit Input(const Cell& cell) : c(cell), random(c.seed), prime(c.workers), work(c.workers) {
    const std::size_t rows = c.once() ? c.entries : c.rows;
    const auto hits = members(rows);
    const auto misses = std::size_t(std::count(hits.begin(), hits.end(), 0));
    live = c.fresh() ? 0 : c.entries;
    total = c.group       ? std::max<std::size_t>(1, misses)
            : c.inserts() ? live + (c.build ? rows : misses)
                          : live;
    // Number the recorded keys by first appearance.
    std::unordered_map<Word, std::uint32_t> numbers;
    std::vector<std::uint32_t> events;
    for (auto key : c.column) {
      auto [at, fresh] = numbers.try_emplace(key, std::uint32_t(numbers.size()));
      events.push_back(at->second);
      if (fresh)
        keys.push_back(key);
    }
    if (!events.empty())
      total = keys.size();
    std::vector<Word> values;
    for (auto i : visits(events.empty() ? total : 0)) {
      // A value without a width is the row number, as in a join.
      values.push_back(c.value ? mix(i + c.seed) >> (64 - 8 * c.value) | 1 : keys.size() + 1);
      keys.push_back(name(i));
    }
    values.resize(total);
    // One cycle passes through every key when each holds the next.
    const auto ring = visits(c.walk ? total : 0);
    for (std::size_t i = 0; i < ring.size(); ++i)
      values[ring[i]] = keys[ring[(i + 1) % total]];
    contents = values;
    std::fill(contents.begin() + live, contents.end(), 0);

    const auto victims = visits(c.verb == Verb::erase ? live : 0);
    std::size_t row = 0, erased = 0, inserted = live;
    for (unsigned w = 0; w < c.workers; ++w) {
      auto share = [&](std::size_t n, unsigned i) { return n * i / c.workers; };
      const auto first = share(live, w), last = share(live, w + 1);
      prime[w].verb = Verb::set;
      prime[w].keys.assign(keys.begin() + first, keys.begin() + last);
      prime[w].values.assign(values.begin() + first, values.begin() + last);

      auto next = first;
      auto existing = [&]() -> std::size_t {
        if (c.hot && random() % 100 < c.hot)
          return random() % std::min<std::size_t>(4, live);
        if (c.verb == Verb::mixed)  // A peer must not change this worker's answers.
          return first + random() % std::max<std::size_t>(1, last - first);
        return c.order == "linear" ? next++ % live : random() % live;
      };
      Work& x = work[w];
      x.verb = c.verb;
      x.window = c.window;
      x.present = c.hit == 100 && !c.fresh();
      auto& answer = answers.emplace_back();
      const auto n = c.walk ? c.window : share(rows, w + 1) - share(rows, w);
      for (std::size_t i = 0; i < n; ++i, ++row) {
        const bool add = c.verb == Verb::add || (c.verb == Verb::mixed && x.adds(i));
        std::size_t p = total;
        if (c.walk) {
          const auto start = random() % total;
          x.keys.push_back(keys[ring[start]]);
          answer.push_back(keys[ring[(start + hops()) % total]]);
          continue;
        } else if (c.build) {
          p = row;
        } else if (c.group) {
          p = !events.empty()       ? events[row]
              : c.order == "linear" ? row * total / rows
                                    : random() % total;
        } else if (hits[row] || (add && !c.inserts())) {
          p = c.verb == Verb::erase ? victims[erased++] : existing();
        } else if (c.inserts()) {
          p = inserted++;
        }
        x.keys.push_back(p < total ? keys[p] : name(random() % total, true));
        const bool read = !add && (c.verb == Verb::get || c.verb == Verb::mixed);
        answer.push_back(!read ? ~Word{} : p < total ? contents[p] : 0);
        if (add)
          ++contents[p];
        else if (c.verb == Verb::set)
          x.values.push_back(contents[p] = values[p] + (p < live));
        else if (c.verb == Verb::erase && p < total)
          contents[p] = 0;
      }
      x.out.assign(n, ~Word{});
    }
  }
  std::size_t hops() const {
    return std::max<std::size_t>(1, c.rows / (std::size_t(c.window) * c.workers));
  }
};

Word now() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
// Resident bytes, or the peak since the last reset. Zero where unavailable.
std::size_t memory(const char* field) {
  std::ifstream in("/proc/self/status");
  for (std::string line; std::getline(in, line);)
    if (line.compare(0, std::char_traits<char>::length(field), field) == 0)
      return std::stoull(line.substr(line.find(':') + 1)) * 1024;
  return 0;
}
// Have the first round allocate as a fresh program would. The memory that
// held the input's ingredients would otherwise hide some of a map's own.
void fresh_heap([[maybe_unused]] bool on) {
#if defined(__GLIBC__)
  // These are glibc's starting values, then where freeing the input took them.
  mallopt(M_MMAP_THRESHOLD, on ? 128 << 10 : 32 << 20);
  mallopt(M_TRIM_THRESHOLD, on ? 128 << 10 : 64 << 20);
  malloc_trim(0);
#endif
}
void reset_peak() {
  std::ofstream("/proc/self/clear_refs") << 5;
}

struct Probe {
  Cell c;
  Input in{c};
  Gate gate{c.workers};
  std::unique_ptr<Index> index;
  std::vector<int> cpus;
  Pairs groups;
  Word start = 0, pause = 0;
  std::vector<Word> walls;
  std::clock_t cpu = 0;
  std::size_t baseline = 0, peak = 0, bytes = 0;
  const std::size_t rounds =
      c.trace    ? 1
      : c.once() ? std::clamp<std::size_t>(c.rows / c.entries, 3, c.workers == 1 ? 16384 : 256)
                 : (c.workers == 1 ? 5 : 15);
  explicit Probe(Cell cell) : c(std::move(cell)) {}

  void create(unsigned round) {
    const auto reserve = std::size_t(in.total * std::uint64_t(c.reserve) / 100);
    Shape s{reserve, c.workers, Word(c.seed) * 65536 + round, c.verb == Verb::get};
    index = c.map == "boost" ? boost(s) : ikeaht(s);
  }
  // Requests that change the population get a table with a new placement
  // in each round. The others repeat on the same one.
  void round(unsigned w, unsigned r) {
    auto& work = in.work[w];
    if (!c.fresh() && (c.once() || !r)) {
      gate([&] { create(r); });
      index->apply(w, in.prime[w]);
      index->settle(w, {});
      gate([&] {
        if (c.frozen)
          index->freeze();
      });
    }
    gate([&] {
      if (!r) {
        fresh_heap(true);
        baseline = memory("VmRSS");
        reset_peak();
      }
      groups.clear();
      cpu -= std::clock();
      start = now();
    });
    if (c.fresh())
      gate([&] { create(r); });
    for (std::size_t hop = c.walk ? in.hops() : 1; hop; --hop) {
      index->apply(w, work);
      if (hop > 1)
        std::swap(work.keys, work.out);
    }
    if (c.once())
      index->settle(w, work);
    if (c.group) {
      gate();
      index->scan(w, groups);
      gate([&] {
        bytes = index->bytes();
        index.reset();
      });
    }
    gate([&] {
      walls.push_back(now() - start);
      cpu += std::clock();
      if (!r) {
        peak = memory("VmHWM") - baseline;
        fresh_heap(false);
      }
    });
    if (!r)
      verify(w);
    gate();
  }
  void verify(unsigned w) {
    check(in.work[w].out == in.answers[w], "wrong answers");
    const auto entries =
        std::size_t(in.total - std::count(in.contents.begin(), in.contents.end(), 0));
    if (c.group) {
      if (w)
        return;
      Pairs expected;
      for (std::size_t p = 0; p < in.total; ++p)
        if (in.contents[p])
          expected.emplace_back(in.keys[p], in.contents[p]);
      std::sort(expected.begin(), expected.end());
      std::sort(groups.begin(), groups.end());
      check(groups == expected, "wrong groups");
      return;
    }
    gate([&] {
      bytes = index->bytes();
      check(index->size() == entries, "wrong number of entries");
    });
    // Read back a sample of up to a million rows through the map itself.
    Work back;
    const auto stride = std::max<std::size_t>(1, in.total >> 20) * c.workers;
    for (std::size_t p = w; p < in.total; p += stride)
      back.keys.push_back(in.keys[p]);
    back.out.resize(back.keys.size());
    index->apply(w, back);
    for (std::size_t p = w, i = 0; p < in.total; p += stride, ++i)
      check(back.out[i] == in.contents[p], "wrong contents");
  }
  // Report every 16,384 rows as they go in. The longest time without
  // control excludes the sampling itself.
  void trace(Work& work) {
    work.watch = [this, since = start, longest = Word{},
                  mark = std::size_t{}](std::size_t rows) mutable {
      longest = std::max(longest, now() - std::max(since, start));
      pause = std::max(pause, longest);
      if (rows / 16384 != mark) {
        std::cout << "row " << rows << ' ' << longest << ' ' << memory("VmRSS") - baseline << ' '
                  << memory("VmHWM") - baseline << ' ' << index->bytes() << '\n';
        reset_peak();
        mark = rows / 16384;
        longest = 0;
      }
      since = now();
    };
  }
  void run() {
    if (!c.cpus.empty())
      for (std::size_t i = 0; i < c.cpus.size();
           i = std::min(c.cpus.find(',', i), c.cpus.size() - 1) + 1)
        cpus.push_back(std::stoi(c.cpus.substr(i)));
    check(cpus.empty() || cpus.size() == c.workers, "name one CPU per worker");
    groups.resize(c.group ? in.total : 0);  // The answer's space is not the map's.
    if (c.trace)
      trace(in.work[0]);
    std::vector<std::thread> team;
    for (unsigned w = 0; w < c.workers; ++w)
      team.emplace_back([this, w] {
        try {
          pin(w);
          in.work[w] = Work(in.work[w]);  // Touch each worker's input from its own CPU.
          for (unsigned r = 0; r < rounds; ++r)
            round(w, r);
        } catch (const std::exception& e) {
          std::cerr << e.what() << std::endl;
          std::_Exit(1);  // Peers may be waiting for this worker.
        }
      });
    for (auto& t : team)
      t.join();
    std::nth_element(walls.begin(), walls.begin() + rounds / 2, walls.end());
    const double rows = c.walk     ? double(in.hops()) * c.window * c.workers
                        : c.once() ? c.entries
                                   : c.rows;
    std::cout << "ns=" << walls[rounds / 2] / rows
              << " cpu=" << cpu * (1e9 / CLOCKS_PER_SEC) / rows / rounds << " bytes=" << bytes
              << " peak=" << peak << " pause=" << pause << '\n';
  }
  void pin([[maybe_unused]] unsigned w) const {
#if defined(__linux__)
    if (cpus.empty())
      return;
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(cpus[w], &one);
    check(!sched_setaffinity(0, sizeof(one), &one), "cannot use that CPU");
#endif
  }
};
}  // namespace
}  // namespace bench

int main(int argc, char** argv) try {
  bench::Probe(bench::Cell(argc, argv)).run();
} catch (const std::exception& e) {
  std::cerr << "probe: " << e.what() << '\n';
  return 2;
}
