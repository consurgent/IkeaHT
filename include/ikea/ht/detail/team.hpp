// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <memory>
#include <stdexcept>
#include <vector>

#include "../types.hpp"
#include "layout.hpp"
#include "overflow.hpp"
#include "session.hpp"
#include "store.hpp"
#include "transport.hpp"
#include "wave.hpp"
#include "word.hpp"
#include "worker.hpp"

namespace ikea::ht::detail {
// Change authority only at an externally synchronized boundary. Construct
// everything that can throw before transferring rehashes and frontier acks.
class Team {
 public:
  Store store;

 private:
  const unsigned box_capacity, credits, probe_width;
  const size_t budget;
  std::vector<Worker> workers, retiring;
  void install(unsigned count, bool freeze) {
    auto period = store.families();
    if (!store.current && !freeze)
      period = std::max(period, std::bit_ceil(count));
    Assignment next{freeze ? 1u : count, period};
    auto per = Port::charge(next.workers, box_capacity, credits, budget);
    std::vector<Worker> incoming;
    incoming.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
      // Frozen readers share access to all keys. Give each a disjoint
      // range as well, for callers that divide a scan between workers.
      incoming.emplace_back(store, per ? box_capacity : probe_width,
                            Stripes(Assignment{count, period}, i));
      if (per)
        incoming.back().port = std::make_unique<Port>(next, i, box_capacity, credits, probe_width,
                                                      budget / count - per);
    }
    if (per)
      for (unsigned dst = 0; dst < count; ++dst)
        for (unsigned src = 0; src < count; ++src)
          incoming[dst].port->connect(src, *incoming[src].port, dst);
    for (auto& w : workers)
      w.owner.rehashes.transfer([&](unsigned region) -> Overflow::Work& {
        return incoming[next.owner(Word(region) << Layout::region_bits)].owner.rehashes;
      });
    store.assign(next, freeze);
    if (!workers.empty() && workers.front().port)
      retiring.swap(workers);
    workers.swap(incoming);
  }

  bool idle() const noexcept {
    if (store.sessions.load(std::memory_order_acquire) || !retiring.empty())
      return false;
    for (auto& w : workers)
      if (w.active())
        return false;
    return true;
  }

  // No detached worker can own a live session. Drop at most one row
  // of the old transport per turn, exclusively on worker zero.
  bool retire(unsigned i) noexcept {
    if (i || retiring.empty())
      return false;
    retiring.pop_back();
    if (retiring.empty())
      std::vector<Worker>().swap(retiring);
    return true;
  }

 public:
  explicit Team(config c, bool map)
      : store(c, map),
        box_capacity(c.box_capacity),
        credits(c.credits),
        probe_width(c.probe_width),
        budget(c.transport_budget) {
    if (!probe_width || probe_width > wave_limit)
      throw std::invalid_argument("probe_width must be between 1 and 256");
    install(c.workers, false);
  }
  unsigned count() const noexcept { return unsigned(workers.size()); }
  Worker& at(unsigned i) { return workers.at(i); }
  bool freeze(unsigned readers) {
    if (!readers)
      throw std::invalid_argument("freeze needs at least one reader");
    if (store.frozen)
      return count() == readers;
    if (!idle() || !settled())
      return false;
    install(readers, true);
    return true;
  }
  bool install_writers(unsigned n, bool from_readers) {
    Layout::check_workers(n);
    if (store.frozen != from_readers || !idle() || (store.current && n > store.families()))
      return false;
    // Even at equal counts, readers have no transport and each sees
    // every region. Only a mutable team can keep the current assignment.
    if (from_readers || count() != n)
      install(n, false);
    return true;
  }
  bool settled() const noexcept {
    if (!retiring.empty())
      return false;
    if (store.current && (store.current->source || Store::pressure(*store.current)))
      return false;
    for (auto& w : workers)
      if (w.owner.busy())
        return false;
    return true;
  }

  bool progress(unsigned i) noexcept {
    if (i >= count()) [[unlikely]]
      contract_violation("progress requires a worker on the current team");
    bool work = workers[i].progress();
    return retire(i) || work;
  }
  // Keep the explicit maintenance path, including retirement and
  // failure handling, out of each caller's typed drive loop.
  [[gnu::noinline]] bool maintain(unsigned i) {
    auto& worker = at(i);
    Worker::Call guard(worker);
    return retire(i) || worker.owner.maintain();
  }
  statistics stats() const {
    auto s = store.stats();
    for (auto& w : workers) {
      s.stalled_workers += w.owner.needs_retry();
      s.avoided += w.repetition.avoided;
      s.observations += w.repetition.observed;
      if (w.port) {
        s.boxes += w.port->sent;
        s.waits += w.port->waits;
        s.transport_bytes += w.port->bytes();
        s.reconstruction_bytes += w.port->workspace();
      }
    }
    for (auto& w : retiring)
      s.retiring_transport_bytes += w.port->bytes();
    s.worker_bytes = sizeof(*this) + sizeof(Worker) * (workers.capacity() + retiring.capacity());
    return s;
  }
};
}  // namespace ikea::ht::detail
