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
struct Command {
  Session& session;
  std::unique_ptr<Command> next;
  explicit Command(Session& s) : session(s) {}
  virtual ~Command() = default;
  // Only application of a request may cross to the owner. The producer
  // alone delivers rows and changes session accounting.
  virtual void apply(Owner&, Wave, unsigned&) const = 0;
  virtual void deliver(Wave, size_t, const size_t* = nullptr) noexcept = 0;
};

struct Session {
  Worker& producer;
  completion status;
  std::unique_ptr<Command> commands;
  std::shared_ptr<Session> next;
  size_t outstanding = 0;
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

// Only one worker drives a producer. Closing during a callback queues
// the session, but cannot retire anything borrowed by the active call.
class alignas(64) Worker {
  Scratch input;
  Command* command = nullptr;
  size_t base = 0;
  unsigned used = 0;
  bool entered = false;
  std::shared_ptr<Session> ready;
  Session* last = nullptr;

  struct Traversal {
    Command* op = nullptr;
    size_t index = 0;
    Word version = 0;
    Cursor cursor;
  } scan;

  void local(Command& op, Wave w, size_t index) noexcept {
    auto& state = op.session.status;
    unsigned done = 0;
    try {
      op.apply(owner, w, done);
    } catch (...) {
      if (!state.execution_error)
        state.execution_error = std::current_exception();
    }
    state.processed += done;
    w.size = done;
    op.deliver(w, index);
    if (!scan.op)
      owner.assist(std::max(1u, done));
  }

  void run_pending() noexcept {
    if (used) {
      auto mix = owner.store.mix;
      for (unsigned i = 0; i < used; ++i)
        input.codes[i] = mix(input.codes[i]);
      local(*command, input.view(used), base);
      used = 0;
      command = nullptr;
    }
  }

  void fragment() noexcept {
    assert(!used && scan.op);
    auto& s = scan.op->session;
    if (scan.version != owner.version) {
      s.status.scan_interrupted = true;
    } else {
      unsigned rows = 0;
      bool end = owner.traverse(scan.cursor, input, rows, width);
      scan.op->deliver(input.view(rows), scan.index);
      if (!end)
        return;
      ++s.status.processed;
    }
    --s.outstanding;
    scan.op = nullptr;
  }

  void enqueue(const std::shared_ptr<Session>& s) noexcept {
    if (last)
      last->next = s;
    else
      ready = s;
    last = s.get();
  }

 public:
  Owner owner;
  unsigned width;
  struct Call {
    Worker& w;
    explicit Call(Worker& w) : w(w) {
      if (w.entered)
        throw std::logic_error("cannot reenter an active IkeaHT worker");
      w.entered = true;
    }
    ~Call() { w.entered = false; }
  };
  Worker(Store& s, unsigned width, Stripes owned = {}) : owner(s, owned), width(width) {
    if (!width || width > wave_limit)
      throw std::invalid_argument("probe_width must be between 1 and 256");
  }

  void close(const std::shared_ptr<Session>& s) noexcept {
    if (s->closed)
      return;
    s->closed = true;
    enqueue(s);
  }

  bool active() const { return entered; }

  bool maintain() {
    if (scan.op)
      return false;
    owner.maintenance_error = nullptr;
    return owner.step();
  }

  bool progress() {
    Call guard(*this);
    bool work = used || scan.op;
    run_pending();
    if (scan.op)
      fragment();
    if (ready) {
      auto s = std::move(ready);
      ready = std::move(s->next);
      if (!ready)
        last = nullptr;
      if (s->outstanding) {
        enqueue(s);
        return work;
      }
      s->complete();
      owner.store.sessions.fetch_sub(1, std::memory_order_release);
      return true;
    }
    if (work || scan.op || owner.maintenance_error)
      return work;
    try {
      return owner.step();
    } catch (...) {
      owner.maintenance_error = std::current_exception();
      return false;
    }
  }

  size_t traverse(Command& op) {
    Call guard(*this);
    auto& s = op.session;
    if (s.status.submitted == std::numeric_limits<size_t>::max())
      throw std::length_error("submission index overflow");
    auto index = s.status.submitted++;
    run_pending();
    while (scan.op)
      fragment();
    ++s.outstanding;
    scan = {&op, index, owner.begin_scan(), {}};
    return index;
  }

  // An individual append to the current partial neither executes work
  // nor calls user code. Leave mixing for the whole column.
  template <bool assigned>
  size_t append(Command& op, Word key, Word operand) {
    auto& count = op.session.status.submitted;
    if (command == &op && !entered && used + 1 < width &&
        count != std::numeric_limits<size_t>::max()) [[likely]] {
      input.codes[used] = key;
      if constexpr (assigned)
        input.values[used] = operand;
      ++used;
      return count++;
    }
    return submit(op, Words(&key, 1), assigned ? Words(&operand, 1) : Words{});
  }

  template <class K, class V>
  size_t submit(Command& cmd, std::span<const K> keys, std::span<const V> values) {
    Call guard(*this);
    auto& count = cmd.session.status.submitted;
    if (keys.size() > std::numeric_limits<size_t>::max() - count)
      throw std::length_error("submission index overflow");
    size_t index = count;
    count += keys.size();
    if (keys.empty())
      return index;
    if (command && command != &cmd)
      run_pending();
    // A following submission by the scanning handle has to observe
    // the scan's position in its FIFO. Other sessions can interleave.
    while (scan.op && &scan.op->session == &cmd.session)
      fragment();
    auto mix = owner.store.mix;
    size_t offset = 0;
    while (offset < keys.size()) {
      if (!used && keys.size() - offset >= width) {
        for (unsigned j = 0; j < width; ++j)
          input.codes[j] = mix(bits(keys[offset + j]));
        if (!values.empty())
          for (unsigned j = 0; j < width; ++j)
            input.values[j] = bits(values[offset + j]);
        local(cmd, input.view(width), index + offset);
        offset += width;
        continue;
      }
      if (!used) {
        command = &cmd;
        base = index + offset;
      }
      unsigned n = unsigned(std::min<size_t>(width - used, keys.size() - offset));
      for (unsigned j = 0; j < n; ++j)
        input.codes[used + j] = bits(keys[offset + j]);
      if (!values.empty())
        for (unsigned j = 0; j < n; ++j)
          input.values[used + j] = bits(values[offset + j]);
      offset += n;
      used += n;
      if (used == width)
        run_pending();
    }
    return index;
  }
};
}  // namespace ikea::ht::detail
