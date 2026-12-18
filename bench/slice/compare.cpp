// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>

#include "native.hpp"

namespace lab::slice {
void flat_map(Trial& row) {
  row.measure<Native<Flat>>();
  const auto& c = row.input.c;
  row.t.boost_api = c.task == "assign" ? "flat.insert_or_assign" : "flat.find";
}

namespace {
struct Study {
  Options c;
  Input input;
  std::span<const Participant> participants;
  void trial(const std::string& path, unsigned rep, unsigned position) {
    Trial row(input);
    auto it = std::ranges::find(participants, path, &Participant::name);
    if (it == participants.end())
      throw std::invalid_argument("unknown slice participant " + path +
                                  ". Available participants are " + c.available);
    it->measure(row);
    check(row.t.wall != 0, "missing slice timing");
    const auto& a = row.before;
    c.outcomes = "," + c.task + "," + c.start + "," + c.pattern;
    auto append = [&](auto... fields) { ((c.outcomes += "," + std::to_string(fields)), ...); };
    auto edits = c.task == "assign" ? 0 : c.requests - input.reads;
    append(c.period, c.burst, input.reads, input.reads ? c.hits : 0, c.hits + edits, c.adjacent,
           c.duplicates, c.trace, input.oracle, a.allocated, a.storage.capacity);
#if defined(_WIN32)
    // Neither minor faults nor involuntary switches are available per thread.
    c.outcomes += ",,";
#else
    append(row.t.faults, row.t.preemptions);
#endif
    report(c, rep, position, path, row.t);
  }
  Study(Options options, std::span<const Participant> p)
      : c(std::move(options)), input(c), participants(p) {}
};
}  // namespace
int run(int argc, char** argv, std::span<const Participant> participants) {
  try {
    Options defaults;
    for (auto& arm : participants) {
      if (!defaults.available.empty())
        defaults.available += ',';
      defaults.available += arm.name;
    }
    auto c = parse(argc, argv, std::move(defaults));
    c.pin(0);
    lab::run(Study(std::move(c), participants));
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "slice: " << e.what() << '\n';
    return 1;
  }
}
}  // namespace lab::slice
