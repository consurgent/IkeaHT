// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include "../types.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
class Owner;
class Worker;
struct Session;
// The binding fixes the reply shape for its entire lifetime. A receipt
// carries only the committed count and any execution error.
enum class Reply : uint8_t { receipt, previous, lookup, scan };

struct Command {
  Session& session;
  std::unique_ptr<Command> next;
  const Reply reply;
  const bool takes_values;
  Command(Session& s, Reply r, bool values) : session(s), reply(r), takes_values(values) {}
  virtual ~Command() = default;

  // Execute on the owner. A failing write still owes the producer
  // the replies for its committed prefix. Only the producer can
  // charge that prefix to the session.
  unsigned execute(Owner& owner, Wave w, std::exception_ptr& error) const noexcept {
    unsigned done = 0;
    try {
      apply(owner, w, done);
    } catch (...) {
      if (!error)
        error = std::current_exception();
    }
    return done;
  }
  void deliver(Wave, size_t, const size_t* = nullptr, const uint8_t* = nullptr) noexcept;

 private:
  virtual void apply(Owner&, Wave, unsigned&) const = 0;
  virtual void visit(Wave, size_t, const size_t*, const uint8_t*) noexcept = 0;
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
  size_t next_index() const noexcept { return status.submitted + queued; }
  std::unique_ptr<Command> commands;
  std::shared_ptr<Session> next;
  size_t outstanding = 0;
  unsigned scanning = 0;
  bool interrupted = false;
  Phase phase = Phase::setup;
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
  [[noreturn, gnu::noinline]] static void reject() {
    throw std::logic_error("submission on a closed handle");
  }
  void check() const {
    if (closed()) [[unlikely]]
      reject();
  }

 private:
  virtual void notify(bool) noexcept {}
};

// Ordinary replies count original requests after any reconstruction.
// Scan rows all share one request, accounted for at the terminal fragment.
inline void Command::deliver(Wave w, size_t base, const size_t* positions,
                             const uint8_t* from) noexcept {
  if (reply != Reply::scan)
    session.status.processed += w.size;
  if (reply != Reply::receipt) {
    session.status.delivered += w.size;
    visit(w, base, positions, from);
  }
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
