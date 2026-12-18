// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include "case.hpp"
#include "construction.hpp"
#include "trace.hpp"
namespace lab {
struct Options : Config {
  void help() const {
    std::cout
        << "ownership job=read|count|build workers=4 entries=1048576 requests=2097152 hit=95\n"
           "  domain=spaced|split_misses|far_misses|dense|wide value_bytes=0 seed=161039\n"
           "  width=128 depth=4 probes=256 window=4096 reserve=100 order=linear|shuffle\n"
           "  skew=0 hot=4 repeats=1 spacing=1 phase=0 absent=0 stream=repeat|independent\n"
           "  reps=3 pmu=0 cpus=0,1,2,3\n"
           "  window=1 queues individuals. Larger windows submit spans.\n"
           "  Reads use flat find. Parallel counts use concurrent visit, with range visits on "
           "spans.\n"
           "  Read strategies="
        << "ikeaht,frozen,boost (teams also use boost_cvisit)\n"
        << "  Count and build strategies=" << write_controls()
        << " (also boost_scalar on parallel count spans)\n";
  }
  void validate() {
    check(job == "read" || update() || job == "build", "ownership supports read, count and build");
    if (strategies.empty()) {
      if (job == "read")
        strategies = read_controls();
      else {
        strategies = write_controls();
        if (update() && workers > 1 && window > 1)
          strategies += ",boost_scalar";
      }
    }
  }
};
struct alignas(64) Stream {
  Counters::Counts events{};
  std::vector<Word> input, output, expected;
  uint64_t start = 0, end = 0, cpu = 0;
};

struct Study {
  Config c;
  unsigned updates = 0;
  std::unique_ptr<Library> mutable_index, frozen_index;
  Boundary writable, shared_reads;
  void populate_or_verify(Library* library, bool build, bool freeze = false) {
    auto active = library->workers();
    check(freeze || active == c.workers, "requested mutable team unavailable");
    std::vector<Word> drains(active);
    library->start();
    std::vector<std::thread> team;
    for (unsigned w = 0; w < active; ++w)
      team.emplace_back([&, w] {
        c.pin(w);
        Word first = Word(c.entries) * w / active;
        auto n = Word(c.entries) * (w + 1) / active - first;
        std::vector<Word> k(n), v(n);
        for (size_t j = 0; j < n; ++j) {
          k[j] = encode(first + j);
          if (build)
            v[j] = value(k[j]);
        }
        if (build) {
          library->run(Library::Job::build, w, k, v, nullptr, 4096);
          auto since = clock_ns();
          library->settle(w);
          drains[w] = clock_ns() - since;
        } else {
          library->run(Library::Job::lookup, w, k, {}, v.data(), 4096);
          for (size_t j = 0; j < n; ++j)
            check(v[j] == value(k[j]) + updates * counts[first + j], "wrong IkeaHT count");
        }
      });
    for (auto& t : team)
      t.join();
    if (build)
      (freeze ? shared_reads : writable).finish(*library, drains, freeze);
    check(library->workers() == c.workers, "requested team unavailable");
    check(library->stats().entries == c.entries, "wrong IkeaHT population");
  }
  // The range and scalar count arms each start every rotation with
  // identical values. Sharing one mutable index would warm the next arm.
  std::atomic_size_t flat_bytes{}, shared_bytes{}, scalar_bytes{};
  Flat flat{MapAlloc(&flat_bytes)};
  Concurrent concurrent{MapAlloc(&shared_bytes)}, scalar{MapAlloc(&scalar_bytes)};
  std::vector<Stream> streams;
  std::vector<Word> counts;

  Word value(Word k) const { return initial_value(c, k); }
  Word encode(Word row, bool absent = false) const { return lab::encode(c, row, absent); }
  explicit Study(Config config) : c(config), streams(c.workers), counts(c.entries) {
    auto paths = split(c.strategies);
    auto fill = [&](auto& table) {
      table.reserve(c.entries);
      for (Word i = 0; i < c.entries; ++i) {
        auto key = encode(i);
        table.emplace(key, value(key));
      }
    };
    for (const auto& path : paths) {
      if (path == "boost") {
        if (c.update() && c.workers > 1)
          fill(concurrent);
        else
          fill(flat);
      } else if (path == "boost_scalar") {
        check(c.update() && c.workers > 1 && c.window > 1,
              "boost_scalar requires parallel count spans");
        fill(scalar);
      } else if (path == "boost_cvisit") {
        check(!c.update() && c.workers > 1, "boost_cvisit requires a parallel read");
        fill(concurrent);
      } else {
        bool freeze = path == "frozen";
        check(freeze || path == "ikeaht", "unknown strategy");
        check(!freeze || !c.update(), "frozen requires a read workload");
        auto& table = freeze ? frozen_index : mutable_index;
        table = std::make_unique<Library>(c.seed, c.workers, c.entries, c.width, c.depth, c.probes);
        populate_or_verify(table.get(), true, freeze);
      }
    }
    draw(0);
  }
  void draw(unsigned rotation) {
    for (auto& s : streams) {
      s.input.clear();
      s.expected.clear();
    }
    generate(
        c,
        [&](unsigned producer, Word k, unsigned row, bool hit) {
          auto& in = streams[producer];
          in.input.push_back(k);
          if (c.update())
            ++counts[row];
          else {
            in.expected.push_back(hit ? value(k) : 0);
          }
        },
        rotation);
    for (auto& s : streams)
      s.output.resize(s.input.size());
  }

  template <bool Write>
  void trial(const std::string& path, unsigned rep, unsigned position) {
    bool actual = path == "ikeaht" || path == "frozen";
    auto* library = path == "frozen" ? frozen_index.get() : mutable_index.get();
    Library::Stats baseline{};
    if (actual) {
      baseline = library->stats();
      library->start();
    }
    bool scalar_visit = path == "boost_scalar", range_read = path == "boost_cvisit";
    bool boost = path == "boost" || scalar_visit || range_read;
    bool flat_index = !range_read && (!Write || c.workers == 1);
    auto& counts_index = scalar_visit ? scalar : concurrent;
    if (!actual && !boost)
      throw std::invalid_argument("unknown strategy " + path);
    std::barrier sync(c.workers);
    std::vector<std::thread> team;
    auto launch = clock_ns();
    for (unsigned w = 0; w < c.workers; ++w)
      team.emplace_back([&, w] {
        c.pin(w);
        Stream& s = streams[w];
        Counters counters;
        if (c.pmu)
          counters.open();
        auto in = Keys(s.input);
        auto out = s.output.data();
        std::fill_n(out, in.size(), UINT64_MAX);
        auto execute = [&](auto op) {
          if (c.window == 1) {
            op(in, out);
          } else {
            for (size_t j = 0; j < in.size(); j += c.window)
              op(in.subspan(j, std::min<size_t>(c.window, in.size() - j)), out + j);
          }
        };
        sync.arrive_and_wait();
        if (c.pmu)
          counters.start();
        auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        s.start = clock_ns();
        if (actual)
          library->run(Write ? Library::Job::count : Library::Job::lookup, w, in, {}, out,
                       c.window);
        else {
          if constexpr (Write) {
            auto increment = [](auto& p) { ++p.second; };
            if (flat_index)
              execute([&](Keys keys, Word*) {
                for (auto k : keys)
                  ++flat.find(k)->second;
              });
            else if (scalar_visit || c.window == 1)
              execute([&](Keys keys, Word*) {
                for (auto k : keys)
                  counts_index.visit(k, increment);
              });
            else
              execute([&](Keys keys, Word*) {
                counts_index.visit(keys.begin(), keys.end(), increment);
              });
          } else if (range_read) {
            lookup(concurrent, in, out, c.window);
          } else {
            const Flat& index = flat;
            execute([&](Keys keys, Word* dst) {
              for (auto k : keys) {
                auto it = index.find(k);
                *dst++ = it == index.end() ? 0 : it->second;
              }
            });
          }
        }
        s.end = clock_ns();
        if (c.pmu)
          s.events = counters.stop();
        s.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
      });
    for (auto& t : team)
      t.join();
    auto end = clock_ns();
    auto first = end, last = launch, latest = launch;
    Counters::Counts totals{};
    Word cpu = 0, boxes = 0, stalls = 0;
    for (auto& s : streams) {
      first = std::min(first, s.start);
      latest = std::max(latest, s.start);
      last = std::max(last, s.end);
      for (unsigned j = 0; j < totals.size(); ++j)
        totals[j] += s.events[j];
      cpu += s.cpu;
      if constexpr (!Write)
        check(s.output == s.expected, "wrong answer");
    }
    auto observation = actual ? library->stats() : Library::Stats{};
    if (actual) {
      boxes = observation.boxes - baseline.boxes;
      stalls = observation.blocked - baseline.blocked;
    }
    if constexpr (Write) {
      if (actual) {
        ++updates;
        populate_or_verify(library, false);
      } else {
        check((flat_index ? flat.size() : counts_index.size()) == c.entries,
              "wrong Boost count population");
        for (size_t j = 0; j < c.entries; ++j) {
          Word key = encode(j), value_read = 0;
          if (flat_index)
            value_read = flat.at(key);
          else
            check(counts_index.cvisit(key, [&](const auto& p) { value_read = p.second; }) == 1,
                  "missing Boost counter");
          check(value_read == value(key) + (rep + 1) * counts[j], "wrong count");
        }
      }
    }
    auto bytes = actual ? observation.bytes : 0;
    Timing t{last - first, cpu, end - launch, latest - first, boxes, stalls, bytes, totals};
    t.storage = observation.storage;
    if (boost) {
      t.storage = flat_index
                      ? Storage::native(flat, flat_bytes)
                      : Storage::native(counts_index, scalar_visit ? scalar_bytes : shared_bytes);
      t.bytes = t.storage.bytes;
      t.boost_api = range_read   ? (c.window == 1 ? "concurrent.cvisit" : "concurrent.bulk_cvisit")
                    : flat_index ? "flat.find"
                    : scalar_visit || c.window == 1 ? "concurrent.visit"
                                                    : "concurrent.bulk_visit";
    }
    for (auto& s : streams)
      t.participants.emplace_back(s.end - s.start, s.cpu);
    t.buffers = observation.buffers;
    if (actual) {
      t.boundary = path == "frozen" ? shared_reads : writable;
      t.reduction(baseline, observation);
    }
    report(c, rep, position, path, t);
  }
  void trial(const std::string& path, unsigned r, unsigned j) {
    if (r && !j && c.stream == "independent")
      draw(r);
    if (c.update())
      trial<true>(path, r, j);
    else
      trial<false>(path, r, j);
  }
};
}  // namespace lab

int main(int argc, char** argv) try {
  auto c = lab::parse<lab::Options>(argc, argv);
  if (c.job == "build")
    lab::run(lab::Construction(c));
  else
    lab::run(lab::Study(c));
} catch (const std::exception& e) {
  std::cerr << "ownership: " << e.what() << '\n';
  return 2;
}
