// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "ht/detail/command.hpp"

namespace ikea::ht {
/// A sequence of indexed submissions on one producer. Move-only.
/// Closing ends admission. Results and completion can follow close.
template <detail::Payload Key, detail::Payload Value>
class handle {
  std::shared_ptr<detail::Session> token;
  template <class Action, class E, class F>
  auto install(E&& edit, F&& result) {
    if (!token)
      throw std::logic_error("binding on an empty handle");
    token->check();
    detail::Worker::Call guard(token->producer);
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
  /// Insert or replace pairs. An optional visitor receives each previous value.
  template <class F = detail::Silent>
  auto bind(op::assign, F&& f = {}) {
    return install<op::assign>(detail::Silent{}, std::forward<F>(f));
  }
  /// Update from membership and the current value at ordered commit.
  template <class E, class F = detail::Silent>
  auto bind(op::edit, E&& edit, F&& f = {}) {
    return install<op::edit>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Remove present keys. An optional visitor receives their prior state.
  template <class F = detail::Silent>
  auto bind(op::remove, F&& f = {}) {
    return install<op::remove>(detail::Silent{}, std::forward<F>(f));
  }
};

/// A fixed-width dictionary. Keep the table alive through all completions.
template <detail::Payload Key, detail::Payload Value>
class table {
  detail::Store store;
  detail::Worker worker;

 public:
  explicit table(config c = {}) : store(c), worker(store, c.probe_width) {}
  table(const table&) = delete;
  table& operator=(const table&) = delete;
  ~table() {
    if (pending())
      std::terminate();
  }
  /// Own the nonthrowing completion until the last accepted request is accounted for.
  template <class F>
  handle<Key, Value> prepare(F&& finish) {
    static_assert(std::is_nothrow_invocable_v<std::decay_t<F>&, completion>,
                  "completion must accept ikea::ht::completion and be noexcept");
    detail::Worker::Call guard(worker);
    auto s = std::make_shared<detail::Listener<std::decay_t<F>>>(worker, std::forward<F>(finish));
    ++worker.pending;
    return handle<Key, Value>(std::move(s));
  }
  /// Drive a pending wave and at most one completion.
  void progress() { worker.progress(); }
  /// Includes handles still open to submissions.
  std::size_t pending() const noexcept { return worker.pending; }
  /// Committed entries, including any earlier requests already executed.
  std::size_t size() const noexcept { return store.count; }
  /// Quiescent requested bytes. Includes worker scratch, excludes user callbacks.
  statistics stats() const {
    auto s = store.stats();
    s.worker_bytes = sizeof(worker);
    return s;
  }
};
}  // namespace ikea::ht
