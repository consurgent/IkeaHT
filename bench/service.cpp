// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include <ikea/ht.hpp>
#include <sstream>

#include "case.hpp"
#include "competitors.hpp"
#include "process.hpp"

namespace lab {
namespace {
namespace ht = ikea::ht;
using Map = ht::table<Word, Word>;

// All timings are per process. Fork before allocating the input or
// starting any thread so the high-water mark cannot leak across arms.
struct Service {
  Config c;
  // Keep the worst loss of control in each equal stretch of input. The
  // worker counts and offsets coincide only on a single producer.
  static constexpr size_t interval = 16384;
  struct Peak {
    Word offset, ns;
  };
  struct alignas(64) Sample {
    Word start = 0, issued = 0, end = 0, cpu = 0;
    Counters::Counts events{};
    Exposure submit, close, progress, maintenance;
    std::vector<Peak> peaks;
  };
  std::vector<Word> keys, values;
  std::unique_ptr<Map> table;
  bool settled = false;
  void settle(std::barrier<>& phase, unsigned w, Sample& s) {
    do {
      if (table->workers() > 1)
        phase.arrive_and_wait();
      if (!w)
        settled = table->settled();
      if (table->workers() > 1)
        phase.arrive_and_wait();
      if (settled)
        return;
      bool work;
      do {
        auto start = clock_ns();
        work = table->maintain(w);
        s.maintenance.note(clock_ns() - start);
      } while (work);
    } while (true);
  }

  size_t reservation() const { return (Word(c.entries) * c.reserve + 99) / 100; }
  std::unique_ptr<Map> create(unsigned n) const {
    return std::make_unique<Map>(ht::config{.initial_capacity = reservation(),
                                            .seed = c.seed,
                                            .probe_width = c.probes,
                                            .workers = n,
                                            .box_capacity = c.width,
                                            .credits = c.depth});
  }
  // A Boost operation finishes immediately. For spans return to the
  // application after the same number of rows using native assignment.
  template <class F>
  void windows(Word begin, Word end, Sample& s, F issue) const {
    for (Word i = begin; i < end; i += c.window) {
      auto count = std::min<Word>(c.window, end - i);
      auto start = clock_ns();
      issue(i, count);
      auto ns = clock_ns() - start;
      s.submit.note(ns, i - begin);
      if (!s.peaks.empty()) {
        auto& peak = s.peaks[i / interval];
        if (ns > peak.ns)
          peak = {i, ns};
      }
    }
  }
  template <class Index>
  void assign(Index& index, unsigned w, Sample& s) const {
    auto edge = [&](unsigned i) { return Word(c.entries) * i / c.workers; };
    windows(edge(w), edge(w + 1), s, [&](Word i, Word count) {
      for (auto j = i; j < i + count; ++j)
        index.insert_or_assign(keys[j], values[j]);
    });
  }
  template <class F>
  void team(unsigned n, F work) {
    std::barrier gate(n);
    std::vector<std::jthread> pool;
    for (unsigned w = 0; w < n; ++w)
      pool.emplace_back([&, w] {
        c.pin(w);
        work(gate, w);
      });
  }
  // Every handle is open at the barrier. A short producer can leave
  // only when the entire team's replies have been delivered.
  void populate(std::barrier<>& gate, unsigned w, Sample& s, bool verify = false) {
    unsigned n = table->workers();
    auto begin = Word(c.entries) * w / n;
    auto end = Word(c.entries) * (w + 1) / n;
    bool ok = false;
    auto h = table->prepare(w, [&](ht::completion x) noexcept {
      ok = x && x.processed == end - begin && x.delivered == (verify ? end - begin : 0);
    });
    if (verify) {
      auto get = h.bind(ht::op::get, [&](auto r) {
        check(r.found && r.key == keys[begin + r.index] && r.value == values[begin + r.index],
              "wrong entry after service");
      });
      gate.arrive_and_wait();
      get(Keys(keys).subspan(begin, end - begin));
    } else {
      auto set = h.bind(ht::op::set);
      gate.arrive_and_wait();
      windows(begin, end, s, [&](Word i, Word count) {
        if (c.window == 1)
          set(keys[i], values[i]);
        else
          set(Keys(keys).subspan(i, count), Keys(values).subspan(i, count));
      });
    }
    auto closing = clock_ns();
    h.close();
    s.close.note(clock_ns() - closing);
    while (table->pending()) {
      auto start = clock_ns();
      table->progress(w);
      s.progress.note(clock_ns() - start);
    }
    check(ok, "service did not finish every request");
  }

  Timing observe(const std::string& path) {
    bool grow = c.job == "growth", freeze = c.job == "freeze", rebuild = path == "rebuild";
    if (freeze)
      check(path == "readers" || path == "resize_first", "unknown freeze strategy");
    else
      check(grow ? path == "ikeaht" || path == "boost" : rebuild || path == "keep",
            "unknown service strategy");
    build_input(c, keys, values);

    Timing t;
    std::atomic_size_t allocated{};
    std::unique_ptr<Flat> flat;
    std::unique_ptr<Concurrent> shared;
    bool native = path == "boost";
    std::vector<Sample> samples(c.workers);
    if (grow && c.workers == 1)
      samples[0].peaks.resize((Word(c.entries) + interval - 1) / interval);
    t.baseline = resident();
    if (!grow) {
      table = create(c.origin);
      team(c.origin, [&](auto& phase, unsigned w) {
        Sample s;
        populate(phase, w, s);
        settle(phase, w, s);
      });
      check(table->size() == keys.size(), "source population mismatch");
      if (path == "resize_first")
        check(c.workers <= table->max_shards(),
              "resize_first needs enough source ranges for the reader team");
      t.initial = table->stats().bytes();
    }
    t.resident = resident();
    std::unique_ptr<Map> original;
    auto from = usage();
    auto launch = clock_ns();
    team(c.workers, [&](auto& phase, unsigned w) {
      Sample& s = samples[w];
      Counters perf;
      if (c.pmu)
        perf.open();
      phase.arrive_and_wait();
      if (c.pmu)
        perf.start();
      auto before = clock_ns(CLOCK_THREAD_CPUTIME_ID);
      s.start = clock_ns();
      if (!w) {
        if (native) {
          if (c.workers == 1) {
            flat = std::make_unique<Flat>(MapAlloc(&allocated));
            if (reservation())
              flat->reserve(reservation());
          } else {
            shared = std::make_unique<Concurrent>(MapAlloc(&allocated));
            if (reservation())
              shared->reserve(reservation());
          }
        } else if (grow || rebuild) {
          original = std::move(table);
          table = create(c.workers);
        } else if (freeze) {
          if (path == "resize_first") {
            check(table->resize_shards(c.workers), "unsupported reassignment");
            while (table->maintain(0)) {}
          }
          check(table->freeze(c.workers), "unsupported or busy transition");
        } else
          check(table->resize_shards(c.workers), "insufficient regions or busy team");
        t.change = clock_ns() - s.start;
      }
      phase.arrive_and_wait();
      if (flat)
        assign(*flat, w, s);
      else if (shared)
        assign(*shared, w, s);
      else if (grow || rebuild)
        populate(phase, w, s);
      s.issued = clock_ns();
      if (!native)
        settle(phase, w, s);
      s.end = native ? s.issued : clock_ns();
      s.cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - before;
      if (c.pmu)
        s.events = perf.stop();
    });
    t.launch = clock_ns() - launch;
    auto until = usage();
    t.peak = std::max({t.resident, resident(), Word(until.ru_maxrss) * 1024});
    t.faults = until.ru_minflt - from.ru_minflt;
    t.preemptions = until.ru_nivcsw - from.ru_nivcsw;
    // A rebuild can retire the source now. Charge the overlap to peak
    // and exclude destruction, as for the ordinary construction arms.
    original.reset();
    t.final = resident();
    auto first = samples[0].start, latest = first, issued = first, last = first;
    for (auto& s : samples) {
      first = std::min(first, s.start);
      latest = std::max(latest, s.start);
      issued = std::max(issued, s.issued);
      last = std::max(last, s.end);
      t.cpu += s.cpu;
      t.submit.add(s.submit);
      t.close.add(s.close);
      t.progress.add(s.progress);
      t.maintenance.add(s.maintenance);
      for (unsigned j = 0; j < t.events.size(); ++j)
        t.events[j] += s.events[j];
    }
    t.wall = last - first;
    t.gap = latest - first;
    t.setup = t.change;
    t.remaining = last - issued;
    t.steps = t.maintenance.calls;
    std::ostringstream fields;
    fields << ','
           << (native ? (c.window == 1 ? "individual" : "loop")
                      : (c.window == 1 ? "queued" : "span"))
           << ',';
    for (auto p : samples[0].peaks)
      fields << p.offset << '/' << p.ns << '|';
    c.outcomes = fields.str();
    if (native) {
      check((flat ? flat->size() : shared->size()) == keys.size(), "wrong Boost population");
      t.storage = flat ? Storage::native(*flat, allocated) : Storage::native(*shared, allocated);
      t.bytes = t.storage.bytes;
      t.boost_api = flat ? "flat.insert_or_assign" : "concurrent.insert_or_assign";
      for (size_t i = 0; i < keys.size(); ++i) {
        auto correct = flat ? flat->at(keys[i]) == values[i] : false;
        if (shared)
          shared->cvisit(keys[i], [&](const auto& p) { correct = p.second == values[i]; });
        check(correct, "wrong Boost value");
      }
      return t;
    }
    auto stats = table->stats();
    t.bytes = stats.bytes();
    t.storage = Storage::describe(stats);
    t.boxes = stats.boxes;
    t.blocked = stats.waits;
    t.buffers = stats.transport_bytes;
    check(table->settled() && table->size() == keys.size(), "unsettled destination");
    team(c.workers, [&](auto& phase, unsigned w) {
      Sample s;
      populate(phase, w, s, true);
    });
    return t;
  }
  void trial(const std::string& path, unsigned rep, unsigned position) {
    isolated([&] { report(c, rep, position, path, observe(path)); });
  }
  explicit Service(Config config) : c(std::move(config)) { c.fields = ",build_call,submit_peaks"; }
};

struct Options : Config {
  Options() { job = "growth"; }
  void help() const {
    std::cout
        << "service job=growth|resize|freeze entries=1048576 workers=4 origin=1 reserve=100\n"
           "width=128 depth=4 probes=256 window=4096 order=linear|shuffle reps=3 seed=161039\n"
           "Use window=1 for individual submissions. Larger windows submit spans.\n"
           "domain=spaced|dense|wide value_bytes=0 cpus=0,1,2,3\n"
           "growth strategies=ikeaht,boost, resize strategies=keep,rebuild, "
           "freeze strategies=readers,resize_first\n";
  }
  void validate() {
    check(service(), "service supports growth, resize and freeze");
    if (strategies.empty()) {
      if (job == "resize")
        strategies = "keep,rebuild";
      else if (job == "freeze")
        strategies = "readers,resize_first";
      else
        strategies = write_controls();
    }
  }
};
}  // namespace
}  // namespace lab

int main(int argc, char** argv) try {
  lab::run(lab::Service(lab::parse<lab::Options>(argc, argv)));
} catch (const std::exception& e) {
  std::cerr << "service: " << e.what() << '\n';
  return 2;
}
