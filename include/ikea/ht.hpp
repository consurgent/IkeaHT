// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include "ht/detail/command.hpp"

namespace ikea::ht {
/// A sequence of indexed submissions on one producer. Move-only.
/// Closing ends admission. Results and completion can follow close.
template <detail::Payload Key, detail::ValueType Value = void>
class handle {
  std::shared_ptr<detail::Session> token;
  template <class Action, class E, class F>
  auto install(E&& edit, F&& result) {
    if (!token)
      throw std::logic_error("binding on an empty handle");
    token->check();
    detail::Worker::Call guard(token->producer);
    if constexpr (!std::is_same_v<Action, op::read> && !std::is_same_v<Action, op::traverse>)
      if (token->producer.owner.store.frozen)
        throw std::logic_error("cannot bind an edit on a frozen table");
    using Op = detail::Operation<Key, Value, Action, std::decay_t<E>, std::decay_t<F>>;
    auto fresh = std::make_unique<Op>(*token, std::forward<E>(edit), std::forward<F>(result));
    auto* p = fresh.get();
    fresh->next = std::move(token->commands);
    token->commands = std::move(fresh);
    return detail::Binding<Key, Value, Op>(token, p);
  }

 public:
  explicit handle(std::shared_ptr<detail::Session> s) : token(std::move(s)) {}
  handle(handle&&) = default;
  handle& operator=(handle&& other) noexcept {
    if (this != &other) {
      close();
      token = std::move(other.token);
    }
    return *this;
  }
  ~handle() { close(); }
  /// Stop admission without executing pending work. Repeated calls are harmless.
  void close() noexcept {
    if (token && !token->closed)
      token->producer.close(token);
  }

  /// Receive a result per key, including misses, with its index across all bindings.
  template <class F>
  auto bind(op::read, F&& f) {
    return install<op::read>(detail::Silent{}, std::forward<F>(f));
  }
  /// Call the binding with no arguments to visit all entries. Each row
  /// carries the scan's index. An intervening write from another handle
  /// can interrupt delivery. Check completion before using the traversal.
  template <class F>
  auto bind(op::traverse, F&& f) {
    return install<op::traverse>(detail::Silent{}, std::forward<F>(f));
  }
  /// Insert set members or assign map values. A visitor can receive each prior state.
  template <class F = detail::Silent>
  auto bind(op::assign, F&& f = {}) {
    return install<op::assign>(detail::Silent{}, std::forward<F>(f));
  }
  /// At ordered commit call a nonthrowing modifier. Maps pass (key, found, value&).
  /// Sets pass (key, found) and use the returned bool as the new membership.
  template <class E, class F = detail::Silent>
  auto bind(op::edit, E&& edit, F&& f = {}) {
    return install<op::edit>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Like modify, with a value operand supplied for each key. The modifier
  /// takes the operand last, after the reference to the current value.
  template <class E, class F = detail::Silent>
    requires(!std::is_void_v<Value>)
  auto bind(op::fold, E&& edit, F&& f = {}) {
    return install<op::fold>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Remove present keys. An optional visitor receives their prior state.
  template <class F = detail::Silent>
  auto bind(op::remove, F&& f = {}) {
    return install<op::remove>(detail::Silent{}, std::forward<F>(f));
  }
};

/// A fixed-width dictionary. Keep the table alive through all completions.
template <detail::Payload Key, detail::ValueType Value = void>
class table {
  detail::Store store;
  std::vector<detail::Worker> team;

  void install(unsigned n, unsigned width) {
    std::vector<detail::Worker> next;
    next.reserve(n);
    for (unsigned i = 0; i < n; ++i)
      next.emplace_back(store, width);
    team.swap(next);
  }

 public:
  explicit table(config c = {}) : store(c, !std::is_void_v<Value>) { install(1, c.probe_width); }
  table(const table&) = delete;
  table& operator=(const table&) = delete;
  ~table() {
    if (pending())
      std::terminate();
  }
  /// Number of independent contexts. Only one thread may drive each context.
  unsigned workers() const noexcept { return unsigned(team.size()); }
  /// True after an irreversible transition to read-only access.
  bool frozen() const noexcept { return store.frozen; }
  /// At an externally synchronized boundary, replace the mutable worker
  /// with direct readers of the settled table. A busy table returns false.
  /// Allocation failure leaves the table unchanged. No entries are copied.
  bool freeze(unsigned readers = 1) {
    if (!readers)
      throw std::invalid_argument("freeze needs at least one reader");
    if (store.frozen)
      return workers() == readers;
    if (pending() || !settled())
      return false;
    for (auto& worker : team)
      if (worker.active())
        return false;
    if (readers != workers())
      install(readers, team.front().width);
    store.frozen = true;
    return true;
  }
  /// Own the nonthrowing completion until the last accepted request is accounted for.
  template <class F>
  handle<Key, Value> prepare(F&& finish) {
    return prepare(0, std::forward<F>(finish));
  }
  /// Prepare on the given producer. It drives admission, result delivery and completion.
  template <class F>
  handle<Key, Value> prepare(unsigned index, F&& finish) {
    static_assert(std::is_nothrow_invocable_v<std::decay_t<F>&, completion>,
                  "completion must accept ikea::ht::completion and be noexcept");
    auto& worker = team.at(index);
    detail::Worker::Call guard(worker);
    auto s = std::make_shared<detail::Listener<std::decay_t<F>>>(worker, std::forward<F>(finish));
    store.sessions.fetch_add(1, std::memory_order_relaxed);
    return handle<Key, Value>(std::move(s));
  }
  /// Drive a pending wave and at most one completion. Return whether this did work.
  bool progress(unsigned worker = 0) { return team.at(worker).progress(); }
  /// Assist a bounded amount of storage work on this worker. Returns
  /// whether it did work. Drive all workers to settle a table.
  bool maintain(unsigned worker = 0) {
    auto& w = team.at(worker);
    detail::Worker::Call guard(w);
    return w.maintain();
  }
  /// At a quiescent boundary, check for unfinished storage work.
  /// Completion of every session does not imply settlement.
  bool settled() const noexcept {
    if (store.current && (store.current->source || detail::Store::pressure(*store.current)))
      return false;
    for (auto& w : team)
      if (w.owner.busy())
        return false;
    return true;
  }
  /// All open or completing sessions. Coordinate producer startup before using
  /// zero as a team exit condition. A frozen reader can finish independently.
  std::size_t pending() const noexcept { return store.sessions.load(std::memory_order_acquire); }
  /// Committed entries. Inspect at a quiescent boundary or after freezing.
  std::size_t size() const noexcept { return store.size(); }
  /// Quiescent requested bytes. Includes worker scratch, excludes user callbacks.
  statistics stats() const {
    auto s = store.stats();
    for (auto& w : team)
      s.stalled_workers += bool(w.owner.maintenance_error);
    s.worker_bytes = sizeof(*this) + sizeof(detail::Worker) * team.capacity();
    return s;
  }
};
}  // namespace ikea::ht
