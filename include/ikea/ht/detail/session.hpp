// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <utility>

#include "../types.hpp"
#include "owner.hpp"

namespace ikea::ht::detail {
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
  // Only application of a request may cross to the owner. The producer
  // alone delivers rows and changes session accounting.
  virtual void apply(Owner&, Wave, unsigned&) const = 0;
  virtual void deliver(Wave, size_t, const size_t* = nullptr,
                       const uint8_t* = nullptr) noexcept = 0;
};

struct Session {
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
  bool closed = false;
  explicit Session(Worker& worker) : producer(worker) {}
  virtual void complete() noexcept = 0;
  virtual ~Session() = default;
  [[noreturn, gnu::noinline]] static void reject() {
    throw std::logic_error("submission on a closed handle");
  }
  void check() const {
    if (closed) [[unlikely]]
      reject();
  }
};

template <class Finish>
struct Listener final : Session {
  std::optional<Finish> fn;
  template <class F>
  Listener(Worker& w, F&& f) : Session(w), fn(std::in_place, std::forward<F>(f)) {}
  void complete() noexcept override {
    while (commands) {
      auto old = std::move(commands);
      commands = std::move(old->next);
    }
    std::invoke(*fn, std::move(status));
    fn.reset();
  }
};

}  // namespace ikea::ht::detail
