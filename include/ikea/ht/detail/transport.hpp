// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <exception>
#include <memory>
#include <stdexcept>
#ifndef __wasm__
#include <thread>
#endif

#include "../types.hpp"
#include "layout.hpp"
#include "owner.hpp"
#include "reduction.hpp"
#include "session.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// A lane has exactly one producer and one owner. Only the signal is
// shared while a box is in flight. Its payload, command and accounting
// cross together in both directions. The producer owns the backing arrays.
class Port {
  enum class Signal : uint8_t { free, published, replied };
  struct alignas(64) Box {
    std::atomic<Signal> signal{Signal::free};
    Command* op = nullptr;
    unsigned count = 0, done = 0;
    Fragment fragment = Fragment::last;
    bool grouped = false;
    index_type index = 0;  // A scan has one index for all its fragments.
    std::exception_ptr error;
    Word *codes, *values;
    index_type* positions;
    uint8_t* found;
    // Keep raw and representative rows together. Switching between
    // them must not publish a nearly empty box on every lane.
    Word tickets[wave_limit / 64];
    void mark(unsigned i) noexcept {
      if (!grouped) {
        std::fill_n(tickets, wave_limit / 64, 0);
        grouped = true;
      }
      tickets[i / 64] |= Word(1) << (i % 64);
    }
    Wave wave(unsigned start, unsigned rows) const {
      return {codes + start, values + start, found + start, rows};
    }
  };

  struct Sender {
    Box* slots;
    Box* partial = nullptr;
    unsigned write = 0, read = 0, claimed = 0;
  };
  struct Receiver {
    Box* slots;
    unsigned read = 0;
    Cursor cursor;
  };
  const unsigned self, capacity, depth, probe_width;
  const Assignment placement;
  std::unique_ptr<Sender[]> send;
  std::unique_ptr<Receiver[]> receive;
  std::unique_ptr<Box[]> boxes;
  std::unique_ptr<Word[]> data;
  std::unique_ptr<index_type[]> indices;
  std::unique_ptr<uint8_t[]> answers;
  unsigned incoming = 0, outgoing = 0, full = 0;
  Replies replies;
  Command* current = nullptr;

  static void advance(unsigned& i, unsigned n) noexcept {
    if (++i == n)
      i = 0;
  }

  void publish(Sender& lane) noexcept {
    auto& box = *lane.partial;
    lane.partial = nullptr;
    advance(lane.write, depth);
    ++sent;
    box.signal.store(Signal::published, std::memory_order_release);
  }
  void seal() noexcept {
    for (unsigned i = 0; i < placement.workers; ++i)
      if (send[i].partial)
        publish(send[i]);
    current = nullptr;
  }

  // A scan reuses the head credit for each fragment. Neither end
  // advances its cursor until the final reply has passed that end.
  void fragment(Receiver& lane, Box& b, Owner& owner) noexcept {
    if (b.fragment == Fragment::stop) {
      owner.end_scan();
      b.fragment = Fragment::last;
      b.done = 0;
      return;
    }
    if (b.fragment != Fragment::more)
      lane.cursor = owner.begin_scan();
    auto rows = b.wave(0, std::min(capacity, probe_width));
    b.fragment = owner.traverse(lane.cursor, rows);
    b.done = rows.size;
  }

  bool execute(Owner& owner) noexcept {
    for (unsigned i = 0; i < placement.workers; ++i) {
      auto& lane = receive[incoming];
      advance(incoming, placement.workers);
      auto& b = lane.slots[lane.read];
      if (b.signal.load(std::memory_order_acquire) != Signal::published)
        continue;
      if (b.op->reply == Reply::scan) {
        fragment(lane, b, owner);
      } else {
        unsigned n = std::min(probe_width, b.count - b.done);
        auto done = b.op->execute(owner, b.wave(b.done, n), b.error);
        b.done += done;
        owner.assist(std::max(1u, done));
        if (b.done < b.count && !b.error)
          return true;
      }
      if (b.fragment != Fragment::more)
        advance(lane.read, depth);
      b.signal.store(Signal::replied, std::memory_order_release);
      return true;
    }
    return false;
  }

  bool deliver() noexcept {
    for (unsigned i = 0; i < placement.workers; ++i) {
      auto& lane = send[outgoing];
      advance(outgoing, placement.workers);
      auto& b = lane.slots[lane.read];
      if (b.signal.load(std::memory_order_acquire) != Signal::replied)
        continue;
      auto& s = b.op->session;
      auto& state = s.status;
      if (b.op->reply == Reply::scan) {
        b.op->deliver(b.wave(0, b.done), b.index);
        if (b.fragment == Fragment::more) {
          // Reuse the head credit for resumption or cursor release.
          if (s.stopping)
            b.fragment = Fragment::stop;
          b.signal.store(Signal::published, std::memory_order_release);
          return true;
        }
        s.end_partition(b.fragment == Fragment::interrupted);
      } else if (b.grouped) {
        // Only nonthrowing reads are reducible. The frame takes
        // responsibility for accounting and the user callback.
        assert(b.op->reply == Reply::lookup && b.done == b.count && !b.error);
        unsigned begin = 0;
        while (begin < b.done) {
          auto bits = b.tickets[begin / 64] >> (begin % 64);
          bool ticket = bits & 1;
          auto n = std::min(
              {(ticket ? unsigned(std::countr_one(bits)) : unsigned(std::countr_zero(bits))),
               64 - begin % 64, b.done - begin});
          auto rows = b.wave(begin, n);
          if (ticket)
            replies.accept(rows, b.positions + begin);
          else
            b.op->deliver(rows, 0, b.positions + begin);
          begin += n;
        }
      } else {
        if (b.error) {
          if (!state.execution_error)
            state.execution_error = b.error;
          b.error = nullptr;
        }
        b.op->deliver(b.wave(0, b.done), 0, b.positions);
      }
      --s.outstanding;
      if (lane.claimed-- == depth)
        --full;
      advance(lane.read, depth);
      b.signal.store(Signal::free, std::memory_order_relaxed);
      return true;
    }
    return false;
  }

  // When drivers outnumber cores, an idle spin can keep the peer we
  // need off the CPU for a whole time slice. Only submission waits
  // here. Each explicit progress call still gives control back.
  void wait_turn(Owner& owner, [[maybe_unused]] unsigned& idle) noexcept {
    if (service(owner))
      return;
#ifndef __wasm__
    if (++idle % 64 == 0)
      std::this_thread::yield();
#endif
  }

  // Charge the credit wait and two-way service loop once per box.
  // Inlining them into the routing loop can displace the common append.
  [[gnu::noinline]] Box& claim(Sender& lane, Command& cmd, Owner* owner) noexcept {
    auto& b = lane.slots[lane.write];
    if (lane.claimed == depth) {
      assert(owner);
      ++waits;
      unsigned idle = 0;
      do {
        wait_turn(*owner, idle);
      } while (lane.claimed == depth);
    }
    if (++lane.claimed == depth)
      ++full;
    assert(b.signal.load(std::memory_order_relaxed) == Signal::free);
    b.op = &cmd;
    b.done = b.count = 0;
    b.grouped = false;
    ++cmd.session.outstanding;
    lane.partial = &b;
    return b;
  }

  static constexpr size_t ends = sizeof(Sender) + sizeof(Receiver);
  static constexpr size_t box_bytes(unsigned rows) {
    return sizeof(Box) + rows * (2 * sizeof(Word) + sizeof(index_type) + sizeof(uint8_t));
  }
  static size_t fixed_bytes(unsigned n, unsigned rows, unsigned credits) {
    return sizeof(Port) + n * (ends + credits * box_bytes(rows));
  }

 public:
  size_t sent = 0, waits = 0;
  // Validate by division before computing the quadratic allocation.
  // Each port can report its own bytes even as a former team retires.
  size_t bytes() const noexcept {
    return fixed_bytes(placement.workers, capacity, depth) + workspace();
  }
  static size_t charge(unsigned n, unsigned rows, unsigned credits, size_t budget) {
    assert(n);
    if (!rows || rows > wave_limit || credits < 2)
      throw std::invalid_argument("a team needs 1 to 256 rows per box and at least two credits");
    if (n == 1)
      return 0;
    auto limit = budget / n;
    if (limit < sizeof(Port) || (limit - sizeof(Port)) / n < ends ||
        ((limit - sizeof(Port)) / n - ends) / box_bytes(rows) < credits)
      throw std::length_error("team exceeds its transport budget");
    return fixed_bytes(n, rows, credits);
  }
  Port(Assignment a, unsigned index, unsigned rows, unsigned credits, unsigned probes, size_t spare)
      : self(index),
        capacity(rows),
        depth(credits),
        probe_width(probes),
        placement(a),
        send(new Sender[a.workers]),
        receive(new Receiver[a.workers]),
        boxes(new Box[size_t(a.workers) * depth]),
        data(new Word[size_t(a.workers) * depth * capacity * 2]),
        indices(new index_type[size_t(a.workers) * depth * capacity]),
        answers(new uint8_t[size_t(a.workers) * depth * capacity]),
        replies(spare) {
    for (unsigned i = 0; i < a.workers; ++i) {
      send[i].slots = boxes.get() + size_t(i) * depth;
      for (unsigned j = 0; j < depth; ++j) {
        auto& b = send[i].slots[j];
        size_t k = (size_t(i) * depth + j) * capacity;
        b.codes = data.get() + 2 * k;
        b.values = b.codes + capacity;
        b.positions = indices.get() + k;
        b.found = answers.get() + k;
      }
    }
  }
  void connect(unsigned source, Port& producer, unsigned dest) noexcept {
    receive[source].slots = producer.send[dest].slots;
  }
  size_t workspace() const noexcept { return replies.bytes(); }

  // Only an empty self lane permits direct execution. Claimed credits
  // include partial boxes, scan continuations and undelivered replies.
  // A stale upstream partition is just another ordinary input column.
  unsigned direct_width(Command& cmd, Words codes) noexcept {
    if (send[self].claimed)
      return 0;
    for (auto code : codes)
      if (placement.owner(code) != self)
        return 0;
    if (current && current != &cmd)
      seal();
    return probe_width;
  }

  // Up to B unassigned rows can fill a partial and start at most one
  // further box per lane. Only this producer can consume that credit.
  // When the guarantee would stall, route to actual destinations only.
  bool reserve_tail(Owner& owner) noexcept {
    if (full)
      service(owner);
    return !full;
  }
  void publish_closed() noexcept {
    if (current && current->session.closed())
      seal();
  }
  bool service(Owner& owner) noexcept {
    // Always give both directions a turn, including during backpressure.
    bool work = execute(owner);
    // One expansion can produce a full wave of callbacks. Stop
    // there, even when one box completed several frames.
    return replies.deliver() || deliver() || work;
  }
  void scan(Command& cmd, index_type index, Owner& owner, scan_scope scope) noexcept {
    if (current)
      seal();
    auto& s = cmd.session;
    unsigned idle = 0;
    while (s.scan_parts)
      wait_turn(owner, idle);
    // Even a partition scan goes through the self lane, behind any
    // queued edits. Claiming a credit can advance earlier replies.
    bool local = scope == scan_scope::partition;
    unsigned first = local ? self : 0;
    unsigned end = local ? self + 1 : placement.workers;
    s.begin_scan(end - first);
    for (unsigned i = first; i < end; ++i) {
      auto& lane = send[i];
      claim(lane, cmd, &owner).index = index;
      publish(lane);
    }
  }
  bool reduce(Command& cmd, index_type base, unsigned total, ReadGroup& group, unsigned n,
              Owner& owner) noexcept {
    size_t ticket;
    if (!replies.reserve(cmd, base, total, group, n, ticket))
      return false;
    route(cmd, {group.rows.codes, nullptr, nullptr, n}, ticket, &owner, true);
    // Even an almost empty packet must afford service to other producers.
    service(owner);
    return true;
  }
  void route(Command& cmd, Wave w, index_type base, Owner* owner, bool grouped = false) noexcept {
    if (current && current != &cmd)
      seal();
    current = &cmd;
    const bool indexed = cmd.reply != Reply::receipt;
    for (unsigned i = 0; i < w.size; ++i) {
      auto& lane = send[placement.owner(w.codes[i])];
      auto& b = lane.partial ? *lane.partial : claim(lane, cmd, owner);
      auto j = b.count++;
      if (grouped)
        b.mark(j);
      b.codes[j] = w.codes[i];
      if (w.values)
        b.values[j] = w.values[i];
      if (indexed)
        b.positions[j] = base + i;
      if (b.count == capacity) {
        publish(lane);
        if (owner)
          service(*owner);
      }
    }
  }
};
}  // namespace ikea::ht::detail
