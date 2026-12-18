// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <fstream>
#include <map>
#include <sstream>

#include "case.hpp"
#include "competitors.hpp"

namespace lab {
struct Workload : Config {
  unsigned documents = 256, passages = 128, record_bytes = 1024, noise = 0, support = 10;
  std::string source = "heldout", normalize = "during", dataset = "demo";
  unsigned select = 100;
  std::string submission = "window";
  std::string labels = "original";
  std::string root = "hub";
  unsigned hops = 0;
  void help() {
    std::cout
        << "applications job=text documents=256 passages=128 record_bytes=1024 noise=0 support=10\n"
           "source=heldout|excerpt normalize=before|during dataset=demo\n"
           "applications job=join dataset=demo requests=2097152 select=100 labels=original|mixed\n"
           "submission=window|queued|buffered|prepared (prepared excludes selection)\n"
           "applications job=bfs root=hub|sample hops=0 labels=original|mixed (0 explores all "
           "levels)\n"
           "Read strategies=ikeaht,frozen,boost (teams also use boost_cvisit,boost_move)\n"
           "applications job=group reserve=100 strategies=ikeaht,boost\n"
           "For group and join use order=recorded|shuffle|sorted.\n"
           "Set IKEA_HT_TRAIN and IKEA_HT_TEST to use your own files with a named dataset.\n"
           "workers=4 seed=161039 reps=3 width=128 depth=4 probes=256 window=4096 pmu=0 "
           "cpus=0,1,2,3\n";
  }
  void option(const std::string& k, const std::string& v, auto number) {
    if (k == "root")
      root = v;
    else if (k == "hops")
      hops = number();
    else if (k == "select")
      select = number();
    else if (k == "submission")
      submission = v;
    else if (k == "labels")
      labels = v;
    else if (k == "documents")
      documents = number();
    else if (k == "passages")
      passages = number();
    else if (k == "record_bytes")
      record_bytes = number();
    else if (k == "noise")
      noise = number();
    else if (k == "support")
      support = number();
    else if (k == "source")
      source = v;
    else if (k == "normalize")
      normalize = v;
    else if (k == "dataset")
      dataset = v;
    else
      throw std::invalid_argument("unknown setting " + k);
  }
  void validate() {
    check(dataset.size() &&
              dataset.find_first_not_of(
                  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") ==
                  std::string::npos,
          "invalid dataset name");
    if (strategies.empty()) {
      if (job == "group")
        strategies = write_controls();
      else {
        strategies = read_controls();
        if (workers > 1)
          strategies += ",boost_move";
      }
    }
    if (job == "bfs") {
      check(labels == "original" || labels == "mixed", "expected original or mixed identifiers");
      check(root == "hub" || root == "sample", "expected hub or sample starting vertex");
      hit = 100;
      return;
    }
    if (job == "join" || job == "group") {
      check(labels == "original" || labels == "mixed", "expected original or mixed identifiers");
      if (order == "linear")
        order = "recorded";
      check(order == "recorded" || order == "shuffle" || order == "sorted", "unknown input order");
      hit = skew = 0;
      if (job == "group") {
        check(reserve <= 1000, "reserve is a percentage from 0 to 1000");
        return;
      }
      check(select <= 100, "select must be a percentage");
      check(submission == "window" || submission == "queued" || submission == "buffered" ||
                submission == "prepared",
            "expected window, queued, buffered or prepared submission");
      return;
    }
    check(job == "text", "expected job=text, join, bfs or group");
    check(documents && documents < (1u << 24) - 1 && record_bytes >= 12 &&
              (record_bytes - 11ull) * documents <= UINT32_MAX &&
              (record_bytes - 11ull) * passages <= UINT32_MAX && passages >= workers &&
              support <= 100 && noise <= 100,
          "invalid document shape");
    check(source == "heldout" || source == "excerpt", "expected heldout or excerpt");
    check(normalize == "before" || normalize == "during", "expected before or during");
    requests = passages * (record_bytes - 11);
    hit = skew = 0;
  }
};

inline Word scramble(Word x) {
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

inline std::vector<Word> column(const char* role) {
  auto name = std::getenv(role);
  if (!name)
    throw std::invalid_argument(std::string("missing file for ") + role);
  std::ifstream file(name, std::ios::binary | std::ios::ate);
  auto size = file.tellg();
  check(size > 0 && size % sizeof(Word) == 0, "expected a nonempty uint64 column");
  std::vector<Word> data(size / sizeof(Word));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(data.data()), size);
  check(file.good(), "input column read error");
  if constexpr (std::endian::native == std::endian::big)
    for (auto& x : data)
      x = __builtin_bswap64(x);
  return data;
}
inline void repetitions(Config& c, Keys keys) {
  for (size_t j = 1; j < keys.size(); ++j)
    c.adjacent += keys[j] == keys[j - 1];
  while (!keys.empty()) {
    std::array<Word, 256> x;
    auto n = std::min(x.size(), keys.size());
    std::copy_n(keys.begin(), n, x.begin());
    auto end = x.begin() + n;
    std::sort(x.begin(), end);
    c.duplicates += end - std::unique(x.begin(), end);
    keys = keys.subspan(n);
  }
}

struct alignas(64) Clock {
  Word start = 0, end = 0, cpu = 0;
  Counters::Counts events{};
};

// Launch workers before timing. Register everyone at one start gate and
// take the interval from the earliest start to the last completed result.
template <class Work>
Timing measure(const Config& c, Work work) {
  std::barrier gate(c.workers);
  std::vector<Clock> clocks(c.workers);
  std::vector<std::thread> team;
  auto launch = clock_ns();
  for (unsigned w = 0; w < c.workers; ++w)
    team.emplace_back([&, w] {
      c.pin(w);
      Counters pmu;
      if (c.pmu)
        pmu.open();
      auto& x = clocks[w];
      gate.arrive_and_wait();
      if (c.pmu)
        pmu.start();
      auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
      x.start = clock_ns();
      work(w);
      x.end = clock_ns();
      x.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
      if (c.pmu)
        x.events = pmu.stop();
    });
  for (auto& thread : team)
    thread.join();
  Timing t;
  Word first = UINT64_MAX, latest = 0, end = 0;
  for (auto& x : clocks) {
    first = std::min(first, x.start);
    latest = std::max(latest, x.start);
    end = std::max(end, x.end);
    t.cpu += x.cpu;
    t.participants.emplace_back(x.end - x.start, x.cpu);
    for (unsigned i = 0; i < t.events.size(); ++i)
      t.events[i] += x.events[i];
  }
  t.gap = latest - first;
  t.wall = end - first;
  t.launch = clock_ns() - launch;
  return t;
}

// A separate dictionary per participant. The three read operators use
// the same construction clocks, columns and setup accounting.
struct ReadIndexes {
  std::unique_ptr<Library> mutable_index, frozen_index;
  Boundary writable, shared_reads;
  std::atomic_size_t serial_bytes{}, moved_bytes{}, concurrent_bytes{};
  std::unique_ptr<Flat> serial, moved;
  std::unique_ptr<Concurrent> concurrent;
  struct Setup {
    Word wall, cpu;
  };
  std::map<std::string, Setup> setup;

  void build(const Workload& c, Keys keys, Keys values) {
    for (auto& name : split(c.strategies)) {
      auto cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
      auto start = clock_ns();
      populate(c, name, keys, values);
      auto wall = clock_ns() - start;
      auto used = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu;
      setup.emplace(name, Setup{wall, used});
    }
  }
  void populate(const Workload& c, const std::string& name, Keys keys, Keys values) {
    if (name == "ikeaht" || name == "frozen") {
      bool freeze = name == "frozen";
      auto& library = freeze ? frozen_index : mutable_index;
      std::vector<Word> drains(c.workers);
      library =
          std::make_unique<Library>(c.seed, c.workers, keys.size(), c.width, c.depth, c.probes);
      library->start();
      measure(c, [&](unsigned w) {
        size_t first = keys.size() * w / c.workers, n = keys.size() * (w + 1) / c.workers - first;
        library->run(Library::Job::build, w, keys.subspan(first, n), values.subspan(first, n),
                     nullptr, 4096);
        auto since = clock_ns();
        library->settle(w);
        drains[w] = clock_ns() - since;
      });
      (freeze ? shared_reads : writable).finish(*library, drains, freeze);
      check(library->stats().entries == keys.size(), "wrong owner index cardinality");
    } else if (name == "boost") {
      serial = std::make_unique<Flat>(MapAlloc(&serial_bytes));
      serial->reserve(keys.size());
      for (size_t j = 0; j < keys.size(); ++j)
        serial->try_emplace(keys[j], values[j]);
      check(serial->size() == keys.size(), "wrong flat map cardinality");
    } else if (name == "boost_cvisit" || name == "boost_move") {
      check(c.workers > 1, "concurrent index construction requires a team");
      bool convert = name == "boost_move";
      auto table =
          std::make_unique<Concurrent>(MapAlloc(convert ? &moved_bytes : &concurrent_bytes));
      table->reserve(keys.size());
      measure(c, [&](unsigned w) {
        for (size_t j = keys.size() * w / c.workers; j < keys.size() * (w + 1) / c.workers; ++j)
          table->try_emplace(keys[j], values[j]);
      });
      // Boost can take the storage of a drained concurrent map directly.
      if (convert)
        moved = std::make_unique<Flat>(std::move(*table));
      else
        concurrent = std::move(table);
      check((convert ? moved->size() : concurrent->size()) == keys.size(),
            "wrong parallel index cardinality");
    } else
      throw std::invalid_argument("unknown read strategy " + name);
  }
  void account(const std::string& path, Timing& t, bool bulk) const {
    auto elapsed = setup.at(path);
    t.setup = elapsed.wall;
    t.setup_cpu = elapsed.cpu;
    if (path == "boost_cvisit") {
      t.storage = Storage::native(*concurrent, concurrent_bytes);
      t.bytes = t.storage.bytes;
      t.boost_api = bulk ? "concurrent.bulk_cvisit" : "concurrent.cvisit";
    } else if (path == "boost" || path == "boost_move") {
      t.storage = Storage::native(flat(path), path == "boost" ? serial_bytes : moved_bytes);
      t.bytes = t.storage.bytes;
      t.boost_api = "flat.find";
    }
  }
  const Flat& flat(const std::string& path) const { return path == "boost" ? *serial : *moved; }

  Timing owners(const std::string& name, auto&& run) {
    auto& library = name == "frozen" ? frozen_index : mutable_index;
    auto b = library->stats();
    library->start();
    auto t = run(*library);
    t.boundary = name == "frozen" ? shared_reads : writable;
    auto s = library->stats();
    t.storage = s.storage;
    t.bytes = s.bytes;
    t.buffers = s.buffers;
    t.reduction(b, s);
    t.blocked = s.blocked - b.blocked;
    t.boxes = s.boxes - b.boxes;
    return t;
  }
  template <class Kernel>
  Timing read(const Workload& c, const std::string& name, Kernel execute) {
    Timing t;
    if (name == "ikeaht" || name == "frozen") {
      t = owners(name, [&](Library& index) {
        return execute([&](unsigned w, Keys in, Word* out) {
          index.run(Library::Job::lookup, w, in, {}, out, c.window);
        });
      });
    } else if (name == "boost_cvisit") {
      bool all_present = c.job == "bfs";
      t = execute([&](unsigned, Keys in, Word* out) {
        lookup(*concurrent, in, out, c.window, all_present);
      });
    } else {
      const auto& index = flat(name);
      t = execute([&](unsigned, Keys in, Word* out) {
        for (auto key : in) {
          auto it = index.find(key);
          *out++ = it == index.end() ? 0 : it->second;
        }
      });
    }
    account(name, t, c.window > 1);
    return t;
  }
};
}  // namespace lab
