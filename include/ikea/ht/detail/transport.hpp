// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cassert>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>
#ifndef __wasm__
#include <thread>
#endif

#include "../types.hpp"
#include "execute.hpp"
#include "layout.hpp"
#include "owner.hpp"
#include "reduction.hpp"
#include "session.hpp"
#include "wave.hpp"
#include "word.hpp"

namespace ikea::ht::detail {
// A lane has exactly one producer and one owner. Only the published flag
// is shared while a box is in flight. Its payload, command and accounting
// cross together in both directions. The producer owns the backing arrays.
//
// Workers can sit on different dies or sockets. Keep a line with one
// writer at a time, and don't let two workers write to the same line.
class Port {
  struct alignas(64) Box {
    std::atomic<bool> published{false};
    Command* op = nullptr;
    unsigned count = 0, done = 0;
    Fragment fragment = Fragment::last;
    bool grouped = false;
    index_type index = 0;  // A scan has one index for all its fragments.
    Failures failures;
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

  // A column can span several cache lines. Give all boxes one aligned
  // byte array and construct each column in it, without zeroing the rows.
  static constexpr size_t line = 64;
  struct Release {
    void operator()(byte* p) const noexcept { ::operator delete[](p, std::align_val_t{line}); }
  };
  static byte* allocate(size_t bytes) {
    auto* p = ::operator new[](bytes, std::align_val_t{line});
    return ::new (p) byte[bytes];
  }
  static constexpr size_t padded(size_t bytes) { return (bytes + line - 1) / line * line; }
  static constexpr size_t payload(unsigned rows) {
    return 2 * padded(rows * sizeof(Word)) + padded(rows);
  }

  struct Sender {
    Box* slots;
    Box* partial = nullptr;
    unsigned write = 0, read = 0, claimed = 0;
    // The peer polls its next box while this side still fills it. Count
    // rows here, and write to the polled cache line once per packet.
    unsigned rows = 0;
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
  std::unique_ptr<byte[], Release> data;
  std::unique_ptr<index_type[]> indices;
  unsigned incoming = 0, outgoing = 0, full = 0;
  Replies replies;
  Command* current = nullptr;

  // The lines that this side is about to fill are still in its peer's
  // cache. Stores complete in order, so each would wait for the transfer
  // before it. Request the whole column first and the transfers overlap.
  static void acquire(const Word* column, unsigned rows) noexcept {
    for (unsigned i = 0; i < rows; i += line / sizeof(Word))
      prefetch_write(column + i);
  }

  static void advance(unsigned& i, unsigned n) noexcept {
    if (++i == n)
      i = 0;
  }

  void publish(Sender& lane, Command& cmd) noexcept {
    auto& box = *std::exchange(lane.partial, nullptr);
    box.op = &cmd;
    box.count = std::exchange(lane.rows, 0u);
    box.done = 0;
    advance(lane.write, depth);
    ++sent;
    box.published.store(true, std::memory_order_release);
  }
  void seal() noexcept {
    for (unsigned i = 0; i < placement.workers; ++i)
      if (send[i].partial)
        publish(send[i], *current);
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
      if (!b.published.load(std::memory_order_acquire))
        continue;
      if (b.op->reply == Reply::scan) {
        fragment(lane, b, owner);
      } else {
        unsigned n = std::min(probe_width, b.count - b.done);
        if (b.op->reply != Reply::receipt)
          acquire(b.values + b.done, n);
        b.op->execute(owner, b.wave(b.done, n), b.failures);
        b.done += n;
        owner.assist(n);
        if (b.done < b.count)
          return true;
      }
      if (b.fragment != Fragment::more)
        advance(lane.read, depth);
      b.published.store(false, std::memory_order_release);
      return true;
    }
    return false;
  }

  bool deliver() noexcept {
    for (unsigned i = 0; i < placement.workers; ++i) {
      auto& lane = send[outgoing];
      advance(outgoing, placement.workers);
      auto& b = lane.slots[lane.read];
      // Only a claimed box beyond the partial one can hold a reply.
      if (lane.claimed == unsigned(lane.partial != nullptr) ||
          b.published.load(std::memory_order_acquire))
        continue;
      auto& s = b.op->session;
      if (b.op->reply == Reply::scan) {
        b.op->deliver(b.wave(0, b.done), b.index);
        if (b.fragment == Fragment::more) {
          // Reuse the head credit for resumption or cursor release.
          if (s.stopping)
            b.fragment = Fragment::stop;
          b.published.store(true, std::memory_order_release);
          return true;
        }
        s.end_partition(b.fragment == Fragment::interrupted);
      } else if (b.grouped) {
        // Only nonthrowing reads are reducible. The frame takes
        // responsibility for accounting and the user callback.
        assert(b.op->reply == Reply::lookup && !b.failures.count);
        unsigned begin = 0;
        while (begin < b.done) {
          auto bits = b.tickets[begin / 64] >> (begin % 64);
          bool ticket = bits & 1;
          auto n = std::min({(ticket ? unsigned(countr_one(bits)) : unsigned(countr_zero(bits))),
                             64 - begin % 64, b.done - begin});
          auto rows = b.wave(begin, n);
          if (ticket)
            replies.accept(rows, b.positions + begin);
          else
            b.op->deliver(rows, 0, b.positions + begin);
          begin += n;
        }
        b.grouped = false;
      } else if (b.failures.count)
        b.op->settle(b.wave(0, b.done), 0, b.positions, b.failures);
      else
        b.op->deliver(b.wave(0, b.done), 0, b.positions);
      --s.outstanding;
      if (lane.claimed-- == depth)
        --full;
      advance(lane.read, depth);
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
    assert(!b.published.load(std::memory_order_relaxed));
    ++cmd.session.outstanding;
    acquire(b.codes, capacity);
    if (cmd.takes_values)
      acquire(b.values, capacity);
    lane.partial = &b;
    return b;
  }

  static constexpr size_t ends = sizeof(Sender) + sizeof(Receiver);
  static constexpr size_t box_bytes(unsigned rows) {
    return sizeof(Box) + payload(rows) + rows * sizeof(index_type);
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
        data(allocate(size_t(a.workers) * depth * payload(rows))),
        indices(new index_type[size_t(a.workers) * depth * capacity]),
        replies(spare) {
    auto* box = boxes.get();
    auto* first = data.get();
    auto* pos = indices.get();
    const auto column = padded(rows * sizeof(Word));
    for (unsigned i = 0; i < a.workers; ++i) {
      send[i].slots = box;
      for (unsigned j = 0; j < depth; ++j, ++box) {
        box->codes = ::new (first) Word[rows];
        box->values = ::new (first + column) Word[rows];
        box->found = ::new (first + 2 * column) uint8_t[rows];
        box->positions = pos;
        pos += rows;
        first += payload(rows);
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
      publish(lane, cmd);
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
      auto j = lane.rows++;
      if (grouped)
        b.mark(j);
      b.codes[j] = w.codes[i];
      if (w.values)
        b.values[j] = w.values[i];
      if (indexed)
        b.positions[j] = base + i;
      if (lane.rows == capacity) {
        publish(lane, cmd);
        if (owner)
          service(*owner);
      }
    }
  }
};
}  // namespace ikea::ht::detail
