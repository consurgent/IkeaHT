// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "transport.hpp"

namespace ikea::ht::detail {
// The typed boundary only has to import a contiguous column of
// payload bits. Pick its widening loop once for the whole column.
class InputColumn {
  const void* input;
  size_t count;
  void (*copy)(Word*, const void*, size_t, unsigned) noexcept;

 public:
  template <Payload T>
  InputColumn(std::span<const T> x) noexcept
      : input(x.data()),
        count(x.size()),
        copy([](Word* out, const void* source, size_t first, unsigned n) noexcept {
          auto* p = static_cast<const T*>(source) + first;
          if constexpr (sizeof(T) == sizeof(Word))
            std::memcpy(out, p, n * sizeof(Word));
          else
            for (unsigned i = 0; i < n; ++i)
              out[i] = bits(p[i]);
        }) {}
  size_t size() const noexcept { return count; }
  bool empty() const noexcept { return !count; }
  void load(Word* out, size_t first, unsigned n) const noexcept { copy(out, input, first, n); }
};

// Only one worker drives a producer. Closing during a callback queues
// the session, but cannot retire anything borrowed by the active call.
class alignas(64) Worker {
  Scratch input;
  Command* command = nullptr;
  size_t base = 0;
  unsigned used = 0;
  bool entered = false;
  bool sealing = false;
  bool operands = false;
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
    if (op.reply != Reply::receipt) {
      w.size = done;
      op.deliver(w, index);
    }
    if (!scan.op)
      owner.assist(std::max(1u, done));
  }

  [[gnu::noinline]] bool reduce(Command& op, unsigned n, size_t index) noexcept {
    ReadGroup group;
    unsigned kept = repetition.select(group, {input.codes, n});
    if (!kept)
      return false;
    if (port) {
      if (!port->reduce(op, index, n, group, kept, owner))
        return false;
    } else {
      owner.read(group.rows.view(kept));
      group.finish(op, index, n);
      if (!scan.op)
        owner.assist(n);
    }
    repetition.avoided += n - kept;
    return true;
  }
  void issue(Command& op, unsigned n, size_t index, bool assigned, bool closing = false) noexcept {
    if (!closing && op.reply == Reply::lookup && repetition.eligible(n) && reduce(op, n, index))
      return;
    if (port)
      port->route(op, {input.codes, assigned ? input.values : nullptr, nullptr, n}, index,
                  closing ? nullptr : &owner);
    else
      local(op, input.view(n), index);
  }
  void run_pending(bool closing = false) noexcept {
    if (used) {
      auto mix = owner.store.mix;
      for (unsigned i = 0; i < used; ++i)
        input.codes[i] = mix(input.codes[i]);
      issue(*command, used, base, operands, closing);
      used = 0;
      command = nullptr;
    }
  }
  void publish_closed() noexcept {
    if (command && command->session.closed)
      run_pending(true);
    port->publish_closed();
    sealing = false;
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
  Repetition repetition;
  unsigned width;
  std::unique_ptr<Port> port;
  struct Call {
    Worker& w;
    explicit Call(Worker& w) : w(w) {
      if (w.entered)
        throw std::logic_error("cannot reenter an active IkeaHT worker");
      w.entered = true;
    }
    ~Call() {
      if (w.sealing)
        w.publish_closed();
      w.entered = false;
    }
  };
  Worker(Store& s, unsigned input_limit, Stripes owned) : owner(s, owned), width(input_limit) {}

  void close(const std::shared_ptr<Session>& s) noexcept {
    if (s->closed)
      return;
    s->closed = true;
    if (port) {
      if (entered)
        sealing = true;
      else
        publish_closed();
    }
    enqueue(s);
  }

  bool active() const { return entered; }

  bool maintain() {
    if (scan.op || (port && port->scanning()))
      return false;
    owner.maintenance_error = nullptr;
    return owner.step();
  }

  bool progress() {
    Call guard(*this);
    bool work;
    if (port)
      work = port->service(owner);
    else {
      work = used || scan.op;
      run_pending();
      if (scan.op)
        fragment();
    }
    // The last reply can close its own handle during delivery.
    // Charge any reserved tail before testing for completion.
    if (sealing)
      publish_closed();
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
    if (work || scan.op || owner.maintenance_error || (port && port->scanning()))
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
    if (port) {
      port->scan(op, index, owner);
      return index;
    }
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

  size_t submit(Command& cmd, InputColumn keys, InputColumn values) {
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
      unsigned n = unsigned(std::min<size_t>(width - used, keys.size() - offset));
      if (!used && (n == width || (port && !port->reserve_tail(owner)))) {
        // Only a tail kept after return needs a credit on every
        // lane. A span in hand can fill the entire mixing column.
        if (port)
          n = unsigned(std::min<size_t>(wave_limit, keys.size() - offset));
        keys.load(input.codes, offset, n);
        for (unsigned j = 0; j < n; ++j)
          input.codes[j] = mix(input.codes[j]);
        if (!values.empty())
          values.load(input.values, offset, n);
        issue(cmd, n, index + offset, !values.empty());
        offset += n;
        continue;
      }
      if (!used) {
        command = &cmd;
        operands = !values.empty();
        base = index + offset;
      }
      keys.load(input.codes + used, offset, n);
      if (!values.empty())
        values.load(input.values + used, offset, n);
      offset += n;
      used += n;
      if (used == width)
        run_pending();
    }
    return index;
  }
};
}  // namespace ikea::ht::detail
