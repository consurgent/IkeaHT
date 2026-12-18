// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include <boost/unordered/unordered_flat_set.hpp>
#include <ikea/ht.hpp>
#include <type_traits>

#include "grouping.hpp"
#include "process.hpp"

namespace lab {
namespace {
namespace ht = ikea::ht;

// Read /proc only on a separate replay. Neither the system calls nor
// walking both generations belongs inside an interruption measurement.
struct Profile : Workload {
  std::string types = "u64";

  Profile() {
    job = "growth";
    workers = reps = 1;
    entries = 1 << 21;
    order = "shuffle";
    domain = "wide";
    window = 64;
    value_bytes = 8;
    reserve = 0;
    strategies = write_controls();
  }
  void help() const {
    std::cout << "trajectory entries=2097152 seed=161039 reserve=0 window=64\n"
                 "domain=wide|dense|spaced value_bytes=8 order=shuffle|linear\n"
                 "types=u64 or a fixed 32-bit stream with types=u32|u32-in-u64|set32\n"
                 "trajectory job=group workers=8 requests=2500000 dataset=name order=recorded\n"
                 "One memory pass per map on Linux. Use service or applications for timings.\n";
  }
  void option(const std::string& k, const std::string& v, auto number) {
    if (k == "types")
      types = v;
    else
      Workload::option(k, v, number);
  }
  void validate() {
    if (types != "u64") {
      check(types == "u32" || types == "u32-in-u64" || types == "set32",
            "expected types=u64, u32, u32-in-u64 or set32");
      check(job == "growth" && domain == "wide" && value_bytes == 8,
            "32-bit profiles set their own domain and value width for growth");
      value_bytes = 4;
    }
    if (job == "group")
      Workload::validate();
    else
      check(job == "growth" && workers == 1, "growth replay needs one worker");
    check(reps == 1 && !pmu, "trajectory needs one pass and no counters");
    for (auto& arm : split(strategies))
      check(arm == "ikeaht" || arm == "boost", "expected ikeaht or boost");
  }
};

// Prepare just the input before forking. No workers have
// started. Each child inherits the same empty output with space reserved
// but no pairs written. The first writes count against the operator.
void groups(const Profile& c) {
  Grouping column(c);
  std::cout << "seed,trace,dataset,workers,entries,strategy,baseline_rss,output_rss,peak_rss,"
               "released_rss,output_bytes,bytes\n";
  for (auto& arm : split(c.strategies))
    isolated([&] {
      auto baseline = resident();
      Word full = 0;
      auto t = column.aggregate(arm, [&] { full = resident(); });
      auto released = resident();
      auto high = std::max({full, released, Word(usage().ru_maxrss) * 1024});
      column.prepare_reference();
      column.verify();
      std::cout << c.seed << ',' << column.c.trace << ',' << c.dataset << ',' << c.workers << ','
                << column.c.entries << ',' << arm << ',' << baseline << ',' << full << ',' << high
                << ',' << released << ',' << column.output.size() * sizeof(Counts::value_type)
                << ',' << t.bytes << '\n';
    });
}

template <class T, bool Set = false>
struct Trace {
  Profile c;
  std::vector<T> keys, values;
  std::string arm;
  Word peak = 0;
  size_t reserve;

  Trace(Profile config, std::string path)
      : c(std::move(config)),
        arm(std::move(path)),
        reserve((Word(c.entries) * c.reserve + 99) / 100) {
    if constexpr (std::is_same_v<T, Word>) {
      if (c.types == "u64") {
        build_input(c, keys, values);
        return;
      }
    }
    // The native u32 and wider APIs receive exactly the same pairs.
    // Permute the row number in 32 bits to keep every key distinct.
    c.pin(0);
    keys.resize(c.entries);
    for (uint32_t i = 0; i < c.entries; ++i) {
      uint32_t x = (i ^ uint32_t(c.seed)) * 0x9e3779b9u;
      keys[i] = x ^ (x >> 16);
    }
    if (c.order == "shuffle")
      shuffle_rows(keys, c.seed);
    if constexpr (!Set)
      values.reserve(c.entries);
    for (auto k : keys) {
      c.trace = (c.trace ^ k) * 0x9E3779B185EBCA87ull;
      if constexpr (!Set) {
        values.push_back(initial_value(c, k));
        c.trace += values.back();
      }
    }
  }
  void point(const char* stage, Word rows, Word live, Word capacity, Word bytes,
             const ht::statistics* stats = nullptr) {
    auto u = usage();
    auto rss = resident();
    peak = std::max({peak, Word(u.ru_maxrss) * 1024, rss});
    std::cout << c.seed << ',' << c.trace << ',' << c.reserve << ',' << c.window << ',' << arm
              << ',' << stage << ',' << rows << ',' << live << ',' << capacity << ',' << bytes
              << ',' << rss << ',' << peak << ',' << u.ru_minflt;
    if (stats) {
      auto& s = *stats;
      std::cout << ',' << s.storage_bytes << ',' << s.ctrl_bytes << ',' << s.overflow_bytes << ','
                << s.overflow_entries << ',' << s.migrating << ',' << s.source_entries << ','
                << s.key_bytes << ',' << s.value_bytes;
    } else {
      std::cout << ",,,,,,,,";
    }
    std::cout << ',' << c.types << '\n';
  }

  // Follow the first touches wave by wave, then every 4,096 inputs.
  // Never close or otherwise drain the handle to take a measurement.
  template <class Submit, class Observe>
  void replay(Submit submit, Observe observe) {
    observe("setup", 0);
    for (Word i = 0; i < keys.size(); i += c.window) {
      auto n = std::min<Word>(c.window, keys.size() - i);
      submit(i, n);
      auto stride = i < 16384 ? 256 : 4096;
      if (i / stride != (i + n) / stride || i + n == keys.size())
        observe("insert", i + n);
    }
  }

  void ikea() {
    ht::table<T, std::conditional_t<Set, void, T>> index(
        {.initial_capacity = reserve, .seed = c.seed, .probe_width = c.probes});
    auto snapshot = [&](const char* stage, Word rows) {
      auto s = index.stats();
      point(stage, rows, index.size(), s.capacity, s.bytes(), &s);
    };
    auto h = index.prepare();
    auto set = h.bind(ht::op::set);
    replay(
        [&](Word i, Word n) {
          if constexpr (Set) {
            if (c.window == 1)
              set(keys[i]);
            else
              set(std::span<const T>(keys).subspan(i, n));
          } else if (c.window == 1) {
            set(keys[i], values[i]);
          } else {
            set(std::span<const T>(keys).subspan(i, n), std::span<const T>(values).subspan(i, n));
          }
        },
        snapshot);
    h.close();
    while (index.pending())
      index.progress();
    check(h.outcome() && h.outcome().processed == keys.size(), "incomplete build");
    snapshot("closed", keys.size());
    while (!index.settled())
      index.maintain();
    snapshot("settled", keys.size());
    check(index.size() == keys.size(), "wrong IkeaHT population");
    auto verify = index.prepare();
    verify.bind(ht::op::get, [&](auto r) {
      check(r.found && r.key == keys[r.index], "missing key");
      if constexpr (!Set)
        check(r.value == values[r.index], "wrong value");
    })(keys);
    verify.close();
    while (index.pending())
      index.progress();
    check(verify.outcome() && verify.outcome().delivered == keys.size(), "incomplete verification");
  }

  void native() {
    std::atomic_size_t allocated{};
    using Native = std::conditional_t<
        Set, boost::unordered_flat_set<T, boost::hash<T>, std::equal_to<T>, MeasuredAllocator<T>>,
        boost::unordered_flat_map<T, T, boost::hash<T>, std::equal_to<T>,
                                  MeasuredAllocator<std::pair<const T, T>>>>;
    Native index{typename Native::allocator_type(&allocated)};
    if (reserve)
      index.reserve(reserve);
    auto snapshot = [&](const char* stage, Word rows) {
      point(stage, rows, index.size(), index.bucket_count(), sizeof(index) + allocated);
    };
    replay(
        [&](Word i, Word n) {
          for (Word j = i; j < i + n; ++j) {
            if constexpr (Set)
              index.insert(keys[j]);
            else
              index.insert_or_assign(keys[j], values[j]);
          }
        },
        snapshot);
    snapshot("settled", keys.size());
    check(index.size() == keys.size(), "wrong Boost population");
    for (size_t i = 0; i < keys.size(); ++i) {
      if constexpr (Set)
        check(index.contains(keys[i]), "missing Boost key");
      else
        check(index.at(keys[i]) == values[i], "wrong Boost value");
    }
  }
  void run() {
    point("input", 0, 0, 0, 0);
    if (arm == "ikeaht")
      ikea();
    else
      native();
  }
};
}  // namespace
}  // namespace lab

int main(int argc, char** argv) try {
  auto c = lab::parse<lab::Profile>(argc, argv);
  if (c.job == "group") {
    lab::groups(c);
    return 0;
  }
  std::cout << "seed,trace,reserve,window,strategy,stage,submitted,live,capacity,bytes,rss,"
               "peak_rss,minor_faults,storage_bytes,ctrl_bytes,overflow_bytes,spills,"
               "migrating,source_entries,key_bytes,packed_value_bytes,types\n";
  for (auto& name : lab::split(c.strategies))
    lab::isolated([&] {
      if (c.types == "set32")
        lab::Trace<uint32_t, true>(c, name).run();
      else if (c.types == "u32")
        lab::Trace<uint32_t>(c, name).run();
      else
        lab::Trace<lab::Word>(c, name).run();
    });
} catch (const std::exception& e) {
  std::cerr << "trajectory: " << e.what() << '\n';
  return 2;
}
