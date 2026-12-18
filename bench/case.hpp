// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(__linux__)
#include <sched.h>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#else
#include <time.h>
#endif

#include <algorithm>
#include <atomic>
#include <barrier>
#include <bit>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "counters.hpp"
#include "engine.hpp"

namespace lab {
using Keys = std::span<const Word>;

#if defined(_WIN32)
inline Word clock_ns() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

inline Word thread_cpu_ns() {
  FILETIME created, exited, kernel, user;
  if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
    throw std::system_error(GetLastError(), std::system_category(), "GetThreadTimes");
  auto ticks = [](FILETIME t) { return Word(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  return (ticks(kernel) + ticks(user)) * 100;
}
#else
#if defined(__APPLE__)
// Darwin's CLOCK_MONOTONIC rounds short intervals to microseconds.
inline constexpr auto wall_clock = CLOCK_MONOTONIC_RAW;
#else
inline constexpr auto wall_clock = CLOCK_MONOTONIC;
#endif
inline uint64_t clock_ns(clockid_t timer = wall_clock) {
  timespec t;
  if (clock_gettime(timer, &t) != 0)
    std::abort();
  return uint64_t(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
}
inline Word thread_cpu_ns() {
  return clock_ns(CLOCK_THREAD_CPUTIME_ID);
}
#endif

inline void check(bool good, const char* why) {
  if (!good)
    throw std::runtime_error(why);
}
struct Config {
  std::string read_controls() const {
    return workers > 1 ? "ikeaht,frozen,boost,boost_cvisit" : "ikeaht,frozen,boost";
  }
  static std::string write_controls() { return "ikeaht,boost"; }
  unsigned workers = 4, entries = 1 << 20, requests = 1 << 21, width = 128, depth = 4,
           window = 4096, hit = 95, reps = 3, skew = 0;
  Word seed = 161039;
  unsigned reserve = 100, probes = 256, origin = 1;
  unsigned repeats = 1, spacing = 1, hot = 4, phase = 0, absent = 0;
  Word hits = 0, adjacent = 0, duplicates = 0, trace = 0;
  std::string order = "linear";
  std::string stream = "repeat";
  unsigned value_bytes = 0;
  bool pmu = false;
  std::string domain = "spaced", job = "read", strategies;
  std::vector<unsigned> cpus;
  void pin([[maybe_unused]] unsigned worker) const {
#if defined(__linux__)
    cpu_set_t cores;
    CPU_ZERO(&cores);
    CPU_SET(cpus[worker], &cores);
    if (sched_setaffinity(0, sizeof(cores), &cores))
      std::abort();
#endif
  }
  bool update() const { return job == "count"; }
  bool read_index() const {
    return job == "read" || job == "text" || job == "join" || job == "bfs";
  }
  bool handoff() const { return job == "resize" || job == "freeze"; }
  bool service() const { return job == "growth" || handoff(); }
  bool application() const {
    return job == "text" || job == "join" || job == "group" || job == "bfs";
  }
  std::string fields, outcomes;
};
inline std::vector<std::string> split(std::string s) {
  std::vector<std::string> v;
  for (size_t i = 0;;) {
    auto j = s.find(',', i);
    v.push_back(s.substr(i, j - i));
    if (j == std::string::npos)
      break;
    i = j + 1;
  }
  return v;
}

inline unsigned number(const std::string& field, const std::string& value) {
  unsigned n = 0;
  auto end = value.data() + value.size();
  auto result = std::from_chars(value.data(), end, n);
  if (result.ec != std::errc{} || result.ptr != end)
    throw std::invalid_argument("expected an unsigned integer for " + field);
  return n;
}

template <class C>
C parse(int argc, char** argv, C c = {}) {
  for (int i = 1; i < argc; ++i) {
    std::string field = argv[i];
    if (field == "--help") {
      c.help();
      std::exit(0);
    }
    auto j = field.find('=');
    check(j != std::string::npos, "expected name=value");
    auto k = field.substr(0, j), v = field.substr(j + 1);
    auto n = [&] { return number(field, v); };
    if (k == "origin")
      c.origin = n();
    else if (k == "repeats")
      c.repeats = n();
    else if (k == "spacing")
      c.spacing = n();
    else if (k == "hot")
      c.hot = n();
    else if (k == "phase")
      c.phase = n();
    else if (k == "absent")
      c.absent = n();
    else if (k == "stream")
      c.stream = v;
    else if (k == "value_bytes")
      c.value_bytes = n();
    else if (k == "probes")
      c.probes = n();
    else if (k == "reserve")
      c.reserve = n();
    else if (k == "order")
      c.order = v;
    else if (k == "pmu") {
      check(v == "0" || v == "1", "expected pmu=0 or pmu=1");
      c.pmu = v == "1";
    } else if (k == "domain")
      c.domain = v;
    else if (k == "workers")
      c.workers = n();
    else if (k == "entries")
      c.entries = n();
    else if (k == "requests")
      c.requests = n();
    else if (k == "width")
      c.width = n();
    else if (k == "depth")
      c.depth = n();
    else if (k == "window")
      c.window = n();
    else if (k == "hit")
      c.hit = n();
    else if (k == "skew")
      c.skew = n();
    else if (k == "seed")
      c.seed = n();
    else if (k == "reps")
      c.reps = n();
    else if (k == "job")
      c.job = v;
    else if (k == "strategies")
      c.strategies = v;
    else if (k == "cpus") {
      for (auto& part : split(v))
        c.cpus.push_back(number(field, part));
    } else if constexpr (requires { c.option(k, v, n); })
      c.option(k, v, n);
    else
      throw std::invalid_argument(field);
  }
  check(c.domain == "spaced" || c.domain == "dense" || c.domain == "wide" ||
            c.domain == "split_misses" || c.domain == "far_misses",
        "unknown key domain");
  check(c.value_bytes <= 8, "value_bytes must be between 0 and 8");
  c.validate();
  auto names = split(c.strategies);
  std::sort(names.begin(), names.end());
  check(!names.front().empty() && std::adjacent_find(names.begin(), names.end()) == names.end(),
        "expected distinct, nonempty strategies");
  check(c.stream == "repeat" || (c.job == "read" && c.stream == "independent"),
        "stream expects repeat or, for reads, independent");
  if (c.job == "build" || c.service()) {
    check(c.repeats == 1 && c.spacing == 1 && c.hot == 4 && !c.phase && !c.absent,
          "repetition and miss controls require reads or counts");
    check(c.order == "linear" || c.order == "shuffle", "unknown construction order");
    check(c.reserve <= 1000, "reserve is a percentage from 0 to 1000");
    c.requests = c.entries;
    c.hit = c.skew = 0;
  }
  if (c.update())
    c.hit = 100;
  check(c.repeats && c.spacing && c.hot && (!c.update() || !c.absent),
        "hot pool size, repeats and spacing must be positive, absent requires reads");
  check(c.workers && c.workers <= 128, "expected 1..128 workers");
  check(c.probes && c.probes <= 256 && c.width && c.width <= 256 && c.depth >= 2,
        "expected probes=1..256, width=1..256 and depth>=2");
  check(c.hit <= 100 && c.skew <= 100, "hit and skew are percentages from 0 to 100");
  check(c.seed && c.entries && c.window && c.reps && c.reps < UINT32_MAX,
        "seed, entries, window and reps must be positive, with reps below UINT32_MAX");
  check(c.requests >= c.workers, "supply at least one request per worker");
  check(c.origin && c.origin <= 128 && (c.job != "resize" || c.workers != c.origin),
        "resize needs distinct teams of 1 through 128 workers");
#if defined(__linux__)
  auto threads = c.handoff() ? std::max(c.origin, c.workers) : c.workers;
  cpu_set_t allowed;
  check(sched_getaffinity(0, sizeof(allowed), &allowed) == 0, "cannot inspect CPU affinity");
  if (c.cpus.empty())
    for (unsigned i = 0; i < CPU_SETSIZE && c.cpus.size() < threads; ++i)
      if (CPU_ISSET(i, &allowed))
        c.cpus.push_back(i);
  check(c.cpus.size() == threads, "supply one available CPU per worker");
  for (auto cpu : c.cpus)
    if (cpu >= CPU_SETSIZE || !CPU_ISSET(cpu, &allowed))
      throw std::invalid_argument("CPU " + std::to_string(cpu) + " is outside the affinity mask");
  if (c.pmu) {
    Counters probe;
    probe.open();
  }
#elif defined(__APPLE__)
  check(!c.service() && c.cpus.empty() && !c.pmu,
        "on macOS use unpinned operator workloads without hardware counters");
#else
  check(c.job == "slice" && c.workers == 1 && c.cpus.empty() && !c.pmu,
        "only unpinned single-worker slices without hardware counters are available here");
#endif
  return c;
}

// Use one dense reference index for checking even when the table is sparse.
inline Word encode(const Config& c, Word row, bool absent = false) {
  if (c.domain == "dense")
    return row + (absent ? c.entries : 0);
  Word z = row * 2 + (absent ^ bool(row & 2));
  // Hold the live keys and negative identity/reuse fixed. Move some
  // or all of the absent rows beyond the populated numerical range.
  if (absent && (c.domain == "far_misses" || (c.domain == "split_misses" && (row & 1))))
    return z | (Word{1} << 62);
  if (c.domain != "wide")
    return z;
  z ^= c.seed;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

// A zero still identifies a missing key in the verification columns.
// The width is an upper bound on the initial value, not the C++ type.
inline Word initial_value(const Config& c, Word key) {
  if (!c.value_bytes)
    return (key & 0x7fff) + (c.update() ? 0x1000000 : 1);
  auto x = (key ^ c.seed) * 0xd6e8feb86659fd93ULL;
  auto v = (x ^ (x >> 32)) >> (64 - 8 * c.value_bytes);
  return v ? v : 1;
}

// std::shuffle can produce different orders for one seed under libc++
// and libstdc++. Use the same draw per row on every target.
inline void shuffle_rows(auto& rows, Word seed) {
  std::mt19937_64 rng(seed);
  for (size_t n = rows.size(); n > 1; --n)
    std::swap(rows[n - 1], rows[rng() % n]);
}

inline void build_input(Config& c, std::vector<Word>& keys, std::vector<Word>& values) {
  c.pin(0);
  keys.resize(c.entries);
  values.resize(c.entries);
  c.trace = 0;

  for (unsigned i = 0; i < c.entries; ++i)
    keys[i] = encode(c, i);
  if (c.order == "shuffle")
    shuffle_rows(keys, c.seed);
  for (unsigned i = 0; i < c.entries; ++i) {
    values[i] = initial_value(c, keys[i]);
    c.trace = (c.trace ^ keys[i]) * 0x9E3779B185EBCA87ull + values[i];
  }
}

struct Exposure {
  Word calls = 0, max_ns = 0, over100 = 0, over200 = 0;
  Word at = 0, early = 0;
  void note(Word ns, Word offset = 0) {
    ++calls;
    if (ns > max_ns)
      at = offset;
    max_ns = std::max(max_ns, ns);
    over100 += ns > 100000;
    over200 += ns > 200000;
    early += ns > 200000 && offset < 65536;
  }
  void add(Exposure x) {
    calls += x.calls;
    if (x.max_ns > max_ns)
      at = x.at;
    max_ns = std::max(max_ns, x.max_ns);
    over100 += x.over100;
    over200 += x.over200;
    early += x.early;
  }
};
// One observation per build. Finish ordinary maintenance in parallel.
// Charge both the quiescent handoff and release of its retired storage.
struct Boundary {
  Word settle = 0, change = 0, reclaim = 0, retired = 0;
  void finish(Library& index, const std::vector<Word>& drains, bool freeze) {
    settle = *std::max_element(drains.begin(), drains.end());
    if (!freeze)
      return;
    auto start = clock_ns();
    check(index.freeze(), "unsettled table at the read boundary");
    change = clock_ns() - start;
    retired = index.stats().retired;
    start = clock_ns();
    index.settle(0);
    reclaim = clock_ns() - start;
    check(!index.stats().retired, "incomplete transport retirement");
  }
};
struct Timing {
  Word wall = 0, cpu = 0, launch = 0, gap = 0, boxes = 0, blocked = 0, bytes = 0;
  Counters::Counts events{};
  Word setup = 0, remaining = 0, steps = 0, buffers = 0;
  Word scratch = 0;
  Word initial = 0, baseline = 0, resident = 0, peak = 0, final = 0, change = 0;
  Word faults = 0, preemptions = 0;
  Word release = 0;
  const char* boost_api = "";
  Exposure submit{}, close{}, progress{}, maintenance{};
  Boundary boundary{};
  Word setup_cpu = 0;
  Storage storage{};
  std::vector<std::pair<Word, Word>> participants{};
  Word avoided = 0, observations = 0, reconstruction = 0;
  bool measured_reduction = false;
  void reduction(const Library::Stats& start, const Library::Stats& end) {
    measured_reduction = true;
    avoided = end.avoided - start.avoided;
    observations = end.observations - start.observations;
    reconstruction = end.reconstruction;
  }
};

inline void report(const Config& c, unsigned rep, unsigned position, const std::string& path,
                   const Timing& t) {
  std::cout << c.workers << ',' << c.entries << ',' << c.requests << ',' << c.hit << ',' << c.skew
            << ',' << c.domain << ',' << c.job << ',' << c.width << ',' << c.depth << ','
            << c.window << ',' << c.reserve << ',' << c.order << ',' << c.probes << ',' << c.pmu
            << ',' << c.seed << ',' << rep << ',' << position << ',' << path << ',' << t.wall << ','
            << t.cpu << ',' << t.launch << ',' << t.gap << ',' << t.boxes << ',' << t.blocked << ','
            << t.bytes;
  for (auto count : t.events)
    std::cout << ',' << count;
  std::cout << ',' << t.setup << ',' << t.remaining << ',' << t.steps << ',' << t.buffers << ','
            << t.scratch << ',' << c.origin << ',' << c.repeats << ',' << c.spacing << ',' << c.hot
            << ',' << c.phase << ',' << c.absent << ',' << c.stream << ',' << c.value_bytes;
  if (c.job == "build" || c.service())
    std::cout << ',' << c.trace;
  std::cout << ',' << t.boost_api;
  if (c.job == "read" || c.update() || c.application())
    std::cout << ',' << c.hits << ',' << c.adjacent << ',' << c.duplicates << ',' << c.trace;
  if (c.job == "read" || c.update() || c.application()) {
    if (t.measured_reduction)
      std::cout << ',' << t.avoided << ',' << t.observations << ',' << t.reconstruction;
    else
      std::cout << ",,,";
  }
  if (c.service()) {
    std::cout << ',' << t.initial << ',' << t.baseline << ',' << t.resident << ',' << t.peak << ','
              << t.final << ',' << t.change;
    for (auto x : {t.submit, t.close, t.progress, t.maintenance})
      std::cout << ',' << x.calls << ',' << x.max_ns << ',' << x.over100 << ',' << x.over200;
    std::cout << ',' << t.submit.at << ',' << t.submit.early << ',' << t.faults << ','
              << t.preemptions;
  }
  if (c.job == "group")
    std::cout << ',' << t.release;
  if (c.read_index())
    std::cout << ',' << t.boundary.settle << ',' << t.boundary.change << ',' << t.boundary.reclaim
              << ',' << t.boundary.retired << ',' << t.setup_cpu;
  std::cout << ',' << t.storage.bytes << ',' << t.storage.ctrl << ',' << t.storage.overflow << ','
            << t.storage.spills << ',' << t.storage.capacity << ',' << t.storage.source << ','
            << t.storage.key_bytes << ',' << t.storage.value_bytes << ',';
  for (auto [wall, cpu] : t.participants)
    std::cout << wall << '/' << cpu << '|';
  std::cout << c.outcomes << '\n' << std::flush;
}

template <class Study>
void run(Study&& study) {
  const auto& c = study.c;
  std::cout << "workers,entries,requests,hit,skew,domain,job,width,depth,window,"
               "reserve,order,probes,pmu,"
               "seed,rep,"
               "position,"
               "strategy,wall_ns,cpu_ns,launch_ns,start_gap_ns,boxes,blocked,bytes,cycles,"
               "instructions,branches,branch_misses,setup_ns,remaining_ns,steps,buffer_bytes,"
               "scratch_bytes,origin,repeats,spacing,hot,phase,absent,stream,value_bytes";
  if (c.job == "build" || c.service())
    std::cout << ",trace";
  std::cout << ",boost_api";
  if (c.job == "read" || c.update() || c.application())
    std::cout << ",hits,adjacent,duplicates,trace";
  if (c.job == "read" || c.update() || c.application())
    std::cout << ",avoided,observations,reconstruction_bytes";
  if (c.service()) {
    std::cout << ",initial_bytes,baseline_rss,initial_rss,peak_rss,final_rss,change_ns";
    for (auto stage : {"submit", "close", "progress", "maintenance"})
      for (auto field : {"calls", "max_ns", "over100", "over200"})
        std::cout << ',' << stage << '_' << field;
    std::cout << ",max_submit_offset,early_submit_over200,minor_faults,preemptions";
  }
  if (c.job == "group")
    std::cout << ",release_ns";
  if (c.read_index())
    std::cout << ",settle_ns,freeze_ns,reclaim_ns,retired_bytes,setup_cpu_ns";
  std::cout << ",storage_bytes,ctrl_bytes,overflow_bytes,spills,capacity,source_entries,key_bytes,"
               "packed_value_bytes,worker_times"
            << c.fields << '\n'
            << std::flush;

  auto choices = split(c.strategies);
  for (unsigned r = 0; r <= c.reps; ++r) {
    for (unsigned j = 0; j < choices.size(); ++j)
      study.trial(choices[j], r, j);
    std::rotate(choices.begin(), choices.begin() + 1, choices.end());
  }
}
}  // namespace lab
