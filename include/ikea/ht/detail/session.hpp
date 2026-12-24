// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "../types.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// A stale call can arrive after notification and even after the table
// has gone. Diagnose broken lifetime and driver contracts without
// dereferencing borrowed state or relying on assertions being enabled.
[[noreturn]] inline void contract_violation(const char* reason) noexcept {
  std::fprintf(stderr, "IkeaHT: %s\n", reason);
  std::fflush(stderr);
  std::terminate();
}

class Owner;
class Worker;
struct Session;
// The binding fixes the reply shape for its entire lifetime. A receipt
// carries only the number of requests and any failures.
enum class Reply : uint8_t { receipt, previous, lookup, scan };

struct Command {
  Session& session;
  std::unique_ptr<Command> next;
  const Reply reply;
  const bool takes_values;
  Command(Session& s, Reply r, bool values) : session(s), reply(r), takes_values(values) {}
  virtual ~Command() = default;

  // Execute on the owner. Requests fail one at a time, except that
  // none can commit without the table's first storage. Only the producer
  // can charge the outcome to the session.
  void execute(Owner& owner, Wave w, Failures& failures) const noexcept {
    try {
      apply(owner, w, failures);
    } catch (...) {
      for (unsigned i = 0; i < w.size; ++i)
        failures.add(w, i);
    }
  }
  void settle(Wave, index_type, const index_type*, Failures&) noexcept;
  void deliver(Wave, index_type, const index_type* = nullptr, const uint8_t* = nullptr) noexcept;

 private:
  virtual void apply(Owner&, Wave, Failures&) const = 0;
  virtual unsigned visit(Wave, index_type, const index_type*, const uint8_t*) noexcept = 0;
};

struct Session {
  // The first nonempty call commits the producer to service. A handle
  // discarded during setup owns no work. Detached work still owes every
  // delivery, but no handle will collect an outcome after notification.
  enum class Phase : uint8_t { setup, running, closed, detached, done };
  Worker& producer;
  // Only one session on the producer may have a queued suffix. Its
  // keys occupy [0, queued) of the producer's input column. A nonzero
  // append_limit allows extending that suffix between worker calls.
  Command* command = nullptr;
  unsigned queued = 0, append_limit = 0;
  completion status;
  index_type next_index() const noexcept { return status.submitted + queued; }
  std::unique_ptr<Command> commands;
  std::shared_ptr<Session> next;
  size_t outstanding = 0;
  unsigned scan_parts = 0;
  bool stopping = false, interrupted = false;
  Phase phase = Phase::setup;

  // One scan per session. Claim all its parts before the first wait
  // for credit, which can run callbacks for an earlier submission.
  void begin_scan(unsigned parts) noexcept {
    assert(!scan_parts && parts);
    scan_parts = parts;
    stopping = interrupted = false;
  }
  // Release one part only on its terminal reply. Stopping delivery
  // cannot undo an interruption already reported by another owner.
  void end_partition(bool invalid) noexcept {
    assert(scan_parts);
    interrupted |= invalid;
    if (--scan_parts == 0) {
      status.scan_stopped |= stopping;
      status.scan_interrupted |= interrupted;
      status.processed += !interrupted;
    }
  }

  bool closed() const noexcept { return phase >= Phase::closed; }
  explicit Session(Worker& worker) : producer(worker) {}
  virtual ~Session() = default;
  void retire(bool report) noexcept {
    while (commands) {
      auto old = std::move(commands);
      commands = std::move(old->next);
    }
    notify(report);
    if (phase == Phase::detached)
      status = {};
    phase = Phase::done;
  }
  index_type reject(rejection reason) noexcept {
    if (status.submission_error == rejection::none)
      status.submission_error = reason;
    return no_index;
  }
  void check() const noexcept {
    IKEAHT_IF_UNLIKELY (closed())
      contract_violation("submission on a closed handle");
  }

 private:
  virtual void notify(bool) noexcept {}
};

// A scan's rows share one index. All other replies count original
// requests, including misses and silent edits, after reconstruction.
inline void Command::deliver(Wave w, index_type base, const index_type* positions,
                             const uint8_t* from) noexcept {
  if (reply == Reply::scan) {
    if (session.stopping)
      return;
  } else {
    session.status.processed += w.size;
    if (reply == Reply::receipt)
      return;
  }
  auto n = visit(w, base, positions, from);
  auto& count = session.status.delivered;
  count = std::min(count, UINT64_MAX - n) + n;
}

// Deliver around the failed requests. They count as submitted, never as
// processed, and have no result.
[[gnu::noinline]] inline void Command::settle(Wave w, index_type base, const index_type* positions,
                                              Failures& failures) noexcept {
  auto& error = session.status.execution_error;
  if (!error)
    error = failures.error;
  if (reply == Reply::receipt) {
    w.size -= failures.count;
    deliver(w, base);
  } else
    for (unsigned i = 0, n; i < w.size; i += n + 1) {
      auto* row = w.found + i;
      n = unsigned(std::find(row, w.found + w.size, Wave::failed) - row);
      deliver({w.codes + i, w.values + i, row, n}, base + i, positions ? positions + i : nullptr);
    }
  failures = {};
}

template <class Finish>
struct Listener final : Session {
  std::optional<Finish> fn;
  template <class F>
  Listener(Worker& w, F&& f) : Session(w), fn(std::in_place, std::forward<F>(f)) {}
  void notify(bool report) noexcept override {
    if (report)
      std::invoke(*fn, completion(status));
    fn.reset();
  }
};

}  // namespace ikea::ht::detail
