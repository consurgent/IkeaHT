// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>

#include "../types.hpp"
#include "layout.hpp"
#include "owner.hpp"
#include "reduction.hpp"
#include "session.hpp"
#include "store.hpp"
#include "transport.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// The typed boundary only has to import a contiguous column of
// payload bits. Pick its widening loop once for the whole column.
class InputColumn {
  const void* input;
  size_t count;
  void (*copy)(Word*, const void*, size_t, unsigned) noexcept;

 public:
  template <class T>
  InputColumn(span<const T> x) noexcept
      : input(x.data()),
        count(x.size()),
        copy([](Word* out, const void* source, size_t first, unsigned n) noexcept {
          static_assert(payload<T>);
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
  Session* partial = nullptr;
  bool entered = false;
  bool sealing = false;
  std::shared_ptr<Session> ready;
  Session* last = nullptr;

  struct Traversal {
    Command* op = nullptr;
    index_type index = 0;
    Cursor cursor;
  } scan;

  void local(Command& op, Wave w, index_type index) noexcept {
    Failures failures;
    op.execute(owner, w, failures);
    IKEAHT_IF_UNLIKELY (failures.count)
      op.settle(w, index, nullptr, failures);
    else
      op.deliver(w, index);
    owner.assist(w.size);
  }

  [[gnu::noinline]] bool reduce(Command& op, unsigned n, index_type index) noexcept {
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
      owner.assist(n);
    }
    repetition.avoided += n - kept;
    return true;
  }
  void issue(Command& op, unsigned n, bool closing = false) noexcept {
    // Account for the whole accepted wave before servicing any replies.
    // Execution failures affect processed, never the assigned indices.
    auto& count = op.session.status.submitted;
    index_type index = count;
    count += n;
    if (!closing && op.reply == Reply::lookup && repetition.eligible(n) && reduce(op, n, index))
      return;
    if (!port)
      return local(op, input.view(n), index);
    // Close may publish a tail but must never run user code. A full
    // local column can skip both copies and still give peers a turn
    // between execution waves, even in a long prepartitioned stream.
    unsigned width = closing ? 0 : port->direct_width(op, {input.codes, n});
    if (!width)
      return port->route(op, {input.codes, op.takes_values ? input.values : nullptr, nullptr, n},
                         index, closing ? nullptr : &owner);
    for (unsigned i = 0; i < n; i += width) {
      local(op, {input.codes + i, input.values + i, input.found + i, std::min(width, n - i)},
            index + i);
      port->service(owner);
    }
  }
  void run_pending(bool closing = false) noexcept {
    if (!partial)
      return;
    auto& s = *std::exchange(partial, nullptr);
    auto n = std::exchange(s.queued, 0u);
    auto mix = owner.store.mix;
    for (unsigned i = 0; i < n; ++i)
      input.codes[i] = mix(input.codes[i]);
    issue(*std::exchange(s.command, nullptr), n, closing);
  }
  void publish_closed() noexcept {
    if (partial && partial->closed())
      run_pending(true);
    port->publish_closed();
    sealing = false;
  }

  void fragment() noexcept {
    assert(!partial && scan.op);
    auto& s = scan.op->session;
    auto rows = input.view(column_limit);
    auto part = owner.traverse(scan.cursor, rows);
    scan.op->deliver(rows, scan.index);
    if (part == Fragment::more) {
      if (!s.stopping)
        return;
      owner.end_scan();
    }
    s.end_partition(part == Fragment::interrupted);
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
  // A queued tail must fit one box per lane. A local column can
  // instead go straight to the probe loop.
  const unsigned column_limit;
  std::unique_ptr<Port> port;
  struct Call {
    Worker& w;
    Call(const Call&) = delete;
    explicit Call(Worker& w) noexcept : w(w) {
      if (w.entered)
        contract_violation("cannot reenter an active worker");
      w.entered = true;
      if (w.partial)
        w.partial->append_limit = 0;
    }
    ~Call() {
      if (w.sealing)
        w.publish_closed();
      // Reopen only an admitted tail with index space for an entire
      // wave. Its final row must take the ordinary path to issue it.
      if (auto* s = w.partial;
          s && !s->closed() && s->status.submitted <= no_index - w.column_limit)
        s->append_limit = w.column_limit - 1;
      w.entered = false;
    }
  };
  Worker(Store& s, unsigned input_limit, Stripes owned)
      : owner(s, owned), column_limit(input_limit) {}

  static void release(std::shared_ptr<Session>& token) noexcept {
    using Phase = Session::Phase;
    auto s = std::move(token);
    if (!s)
      return;
    if (s->phase == Phase::setup)
      return s->producer.discard(*s);
    if (!s->closed())
      s->producer.close(s);
    // A surviving binding only needs to diagnose use after close.
    // Don't retain exception objects for the lifetime of those aliases.
    if (s->phase == Phase::done)
      s->status = {};
    else
      s->phase = Phase::detached;
  }

  void discard(Session& s) noexcept {
    // A destructor can release another handle on this same producer.
    // Keep the worker guarded through destruction of all user objects.
    std::optional<Call> guard;
    if (!entered)
      guard.emplace(*this);
    s.phase = Session::Phase::detached;
    s.retire(false);
    owner.store.sessions.fetch_sub(1, std::memory_order_release);
  }

  void close(const std::shared_ptr<Session>& s) noexcept {
    s->phase = Session::Phase::closed;
    s->append_limit = 0;
    if (port) {
      if (entered)
        sealing = true;
      else
        publish_closed();
    }
    enqueue(s);
  }

  bool active() const noexcept { return entered; }

  bool progress() noexcept {
    Call guard(*this);
    bool work;
    if (port)
      work = port->service(owner);
    else {
      work = partial || scan.op;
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
      s->retire(true);
      owner.store.sessions.fetch_sub(1, std::memory_order_release);
      return true;
    }
    return work || owner.assist();
  }

  index_type traverse(Command& op, scan_scope scope) noexcept {
    Call guard(*this);
    auto& s = op.session;
    if (s.next_index() == no_index)
      return s.reject(rejection::index_limit);
    s.phase = Session::Phase::running;
    run_pending();
    auto index = s.status.submitted++;
    if (port) {
      port->scan(op, index, owner, scope);
      return index;
    }
    while (scan.op)
      fragment();
    ++s.outstanding;
    s.begin_scan(1);
    scan = {&op, index, owner.begin_scan(scope)};
    return index;
  }

  // The token may outlive both the callable and the producer. Close
  // revokes the limit before either can disappear. Keep construction
  // of the one-row columns out of the ordinary append loop.
  [[gnu::noinline]] index_type boundary(Command& op, Word key, Word value) noexcept {
    return submit(op, Words(&key, 1), op.takes_values ? Words(&value, 1) : Words{});
  }
  template <bool assigned>
  static index_type append(Session& s, Command* const& op, Word key, Word operand = 0) noexcept {
    unsigned i = s.queued;
    IKEAHT_IF_LIKELY (i < s.append_limit && s.command == op) {
      s.producer.input.codes[i] = key;
      if constexpr (assigned)
        s.producer.input.values[i] = operand;
      s.queued = i + 1;
      return s.status.submitted + i;
    }
    s.check();
    return s.producer.boundary(*op, key, operand);
  }

  index_type submit(Command& cmd, const InputColumn& keys,
                    const InputColumn& values = Words{}) noexcept {
    Call guard(*this);
    auto& s = cmd.session;
    index_type index = s.next_index();
    IKEAHT_IF_UNLIKELY (cmd.takes_values && keys.size() != values.size())
      return s.reject(rejection::unequal_columns);
    IKEAHT_IF_UNLIKELY (keys.size() > no_index - index)
      return s.reject(rejection::index_limit);
    if (keys.empty())
      return index;
    // Serving an earlier request can destroy the admitting handle before
    // we have copied the first key. Its operation must survive this call.
    s.phase = Session::Phase::running;
    if (partial && partial->command != &cmd)
      run_pending();
    // A following submission by the scanning handle has to observe
    // the scan's position in its FIFO. Other sessions can interleave.
    while (scan.op && &scan.op->session == &s)
      fragment();
    auto mix = owner.store.mix;
    size_t offset = 0;
    while (offset < keys.size()) {
      unsigned n = unsigned(std::min<size_t>(column_limit - s.queued, keys.size() - offset));
      if (!s.queued && (n == column_limit || (port && !port->reserve_tail(owner)))) {
        // Only a tail kept after return needs a credit on every
        // lane. A span in hand can fill the entire mixing column.
        if (port)
          n = unsigned(std::min<size_t>(wave_limit, keys.size() - offset));
        keys.load(input.codes, offset, n);
        for (unsigned j = 0; j < n; ++j)
          input.codes[j] = mix(input.codes[j]);
        if (!values.empty())
          values.load(input.values, offset, n);
        issue(cmd, n);
        offset += n;
        continue;
      }
      if (!s.queued) {
        partial = &s;
        s.command = &cmd;
      }
      keys.load(input.codes + s.queued, offset, n);
      if (!values.empty())
        values.load(input.values + s.queued, offset, n);
      offset += n;
      s.queued += n;
      if (s.queued == column_limit)
        run_pending();
    }
    return index;
  }
};
}  // namespace ikea::ht::detail
