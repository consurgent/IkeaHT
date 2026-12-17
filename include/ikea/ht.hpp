// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <exception>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "ht/detail/binding.hpp"
#include "ht/detail/layout.hpp"
#include "ht/detail/session.hpp"
#include "ht/detail/store.hpp"
#include "ht/detail/team.hpp"
#include "ht/detail/word.hpp"
#include "ht/detail/worker.hpp"
#include "ht/types.hpp"  // IWYU pragma: export

namespace ikea::ht {
template <detail::Payload Key, detail::ValueType Value>
class table;

/// A copy of a mutable team's routing rule. It owns no storage and
/// can be shared across threads or kept after the table is gone.
/// Use it to place upstream work. Every handle still accepts any key.
template <detail::Payload Key>
class routing {
  template <detail::Payload K, detail::ValueType V>
  friend class table;
  detail::Permutation mix;
  detail::Assignment placement;
  explicit routing(const detail::Store& s) noexcept : mix(s.mix), placement(s.placement) {}

 public:
  /// Number of destinations when the rule was captured.
  unsigned workers() const noexcept { return placement.workers; }
  /// Owner index in [0, workers()). Constant time, no access to the table.
  unsigned operator()(const Key& key) const noexcept {
    return placement.owner(mix(detail::bits(key)));
  }
  /// Equal rules send every key to the same worker. The comparison
  /// includes the permutation, team size and assignment period.
  bool operator==(const routing&) const = default;
};

/// A move-only sequence of submissions driven by one producer. Bind once
/// and call the returned object with individual requests or spans. Requests
/// on the same key execute in submission order within this handle. Results
/// can arrive in any order, including during another submission.
///
/// Each bind allocates and owns its decayed callables until just before
/// completion. Keep any referenced objects alive through completion. Copies
/// of the binding share those callables and may outlive the closed handle.
/// Binding or submitting after close throws std::logic_error. A result or
/// completion callback may close a handle on its own producer. No other
/// call that drives that worker may reenter it.
///
/// Bindings return the first index assigned by a call. Spans borrow their
/// inputs until return and leave completion to the caller. Submission may
/// wait for a peer to supply a transport credit. Throwing result visitors
/// are recorded in completion::callback_error and delivery continues.
template <detail::Payload Key, detail::ValueType Value = void>
class handle {
  friend class table<Key, Value>;
  std::shared_ptr<detail::Session> token;
  explicit handle(std::shared_ptr<detail::Session> s) : token(std::move(s)) {}

  template <class Action, class E, class F>
  auto install(E&& edit, F&& result) {
    using Op = detail::Operation<Key, Value, Action, std::decay_t<E>, std::decay_t<F>>;
    detail::Registration pending(token, Op::writes);
    auto fresh =
        std::make_unique<Op>(*pending.session, std::forward<E>(edit), std::forward<F>(result));
    auto* command = pending.attach(std::move(fresh));
    return detail::Binding<Key, Value, Action>(std::move(pending.session), command);
  }

 public:
  /// Transfer admission. Existing bindings still address the same sequence.
  handle(handle&&) = default;
  /// Close any replaced sequence before transferring admission.
  handle& operator=(handle&& other) noexcept {
    if (this != &other) {
      close();
      token = std::move(other.token);
    }
    return *this;
  }
  /// Close without waiting. The producer must still drive completion.
  ~handle() { close(); }
  /// Stop admission and dispatch partial boxes without waiting or calling
  /// user code. A call in progress finishes its admitted input first. Local
  /// tails can execute on the next progress call. Repeated calls are harmless.
  void close() noexcept {
    if (token && !token->closed)
      token->producer.close(token);
  }

  /// Read keys. The producer calls f(result<Key, Value>) for each executed
  /// request, including misses. The index counts from zero across all bindings.
  template <class F>
  auto bind(op::get_t, F&& f) {
    return install<op::get_t>(detail::Silent{}, std::forward<F>(f));
  }
  /// Call the binding with no arguments to visit entries in unspecified order.
  /// Each result carries the scan's index. There is no concurrent snapshot.
  /// Edits and generation changes can interrupt a traversal. Check completion
  /// before using it. A stable table yields each key exactly once. A later
  /// submission on this handle may have to advance the traversal first.
  template <class F>
  auto bind(op::scan_t, F&& f) {
    return install<op::scan_t>(detail::Silent{}, std::forward<F>(f));
  }
  /// Insert set members or assign map values. Supply one value per map key.
  /// An optional visitor receives each prior state, including absence.
  template <class F = detail::Silent>
  auto bind(op::set_t, F&& f = {}) {
    return install<op::set_t>(detail::Silent{}, std::forward<F>(f));
  }
  /// Invoke edit at ordered commit. It must be const-callable, nonthrowing
  /// and safe on concurrent owners. Maps pass (key, found, value&), initially
  /// zero bits on a miss. Return void to store the value or a modify_action.
  /// Sets pass (key, found) and use the returned bool as the new membership.
  /// The optional producer visitor receives the state before the edit.
  template <class E, class F = detail::Silent>
  auto bind(op::modify_t, E&& edit, F&& f = {}) {
    return install<op::modify_t>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Like modify, with a separate map operand per request. Concurrent owners
  /// invoke the same const, nonthrowing edit(key, found, value&, operand).
  /// The optional producer visitor receives the prior state.
  template <class E, class F = detail::Silent>
    requires(!std::is_void_v<Value>)
  auto bind(op::combine_t, E&& edit, F&& f = {}) {
    return install<op::combine_t>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Remove present keys. An optional visitor receives the prior state,
  /// including misses.
  template <class F = detail::Silent>
  auto bind(op::erase_t, F&& f = {}) {
    return install<op::erase_t>(detail::Silent{}, std::forward<F>(f));
  }
};

/// A fixed-width map or, with Value omitted, a set. Keys compare by bits.
/// Use padding-free, trivially copyable types of at most eight bytes. The
/// all-zero representation must be a valid map value.
///
/// The application drives the workers. Give each worker one exclusive
/// driver, including calls through its handles and bindings. Synchronize
/// all drivers before inspecting mutable storage or changing the team.
template <detail::Payload Key, detail::ValueType Value = void>
class table {
  detail::Team team;

 public:
  /// Allocate workers and any transport. Storage is lazy. Invalid settings
  /// throw std::invalid_argument and excess reservations or transport can
  /// throw std::length_error. Allocation and random source errors propagate.
  explicit table(config c = {}) : team(c, !std::is_void_v<Value>) {}
  table(const table&) = delete;
  table& operator=(const table&) = delete;
  /// Stop all drivers and finish every session first. Destruction with
  /// pending sessions calls std::terminate. Settlement is optional.
  ~table() {
    if (pending())
      std::terminate();
  }
  /// Number of independent contexts. Only one thread may drive each context.
  unsigned workers() const noexcept { return team.count(); }
  /// True after an irreversible transition to read-only access.
  bool frozen() const noexcept { return team.store.frozen; }
  /// Capture the current key-to-worker rule. May run alongside ordinary
  /// worker calls. Synchronize with resize and freeze. Growth preserves
  /// the rule. Recapture it after a change of team and discard it after
  /// freeze, when this call throws std::logic_error. Submissions always
  /// use the current rule, even when the producer used an older one.
  ikea::ht::routing<Key> routing() const {
    if (frozen())
      throw std::logic_error("a frozen table has no mutable owners");
    return ikea::ht::routing<Key>(team.store);
  }
  /// At a synchronized boundary replace a drained, settled mutable team
  /// with direct readers. A busy table returns false. Worker zero retires
  /// any detached transport incrementally through progress or maintain.
  /// No entries are copied. Allocation failure leaves the table unchanged.
  /// Zero readers throws std::invalid_argument. Repeating freeze succeeds
  /// only with the same reader count.
  [[nodiscard]] bool freeze(unsigned readers = 1) { return team.freeze(readers); }
  /// Geometric limit on mutable owners at a synchronized boundary, including
  /// any migrating source. The transport budget can impose a tighter limit.
  unsigned max_shards() const noexcept {
    return team.store.current ? team.store.families() : detail::Layout::max_regions;
  }
  /// Reassign existing region families between calls on all workers.
  /// Requires no live session, detached team or frozen readers. Returns
  /// false on those conflicts or above max_shards(). No entries move.
  /// Zero or an unsupported count throws std::invalid_argument. An excess
  /// transport request throws std::length_error. On failure the original
  /// team and its progress remain intact.
  [[nodiscard]] bool resize_shards(unsigned n) { return team.resize(n); }
  /// Prepare on worker zero. Own the nonthrowing finish(completion) until
  /// all accepted requests and their result deliveries are accounted for.
  template <class F>
  handle<Key, Value> prepare(F&& finish) {
    return prepare(0, std::forward<F>(finish));
  }
  /// Allocate a session on this producer. It calls finish(completion) once
  /// from progress after close and final delivery. The callable must be
  /// noexcept. A bad worker index throws std::out_of_range. On a synchronous
  /// exception after preparation, close and drive the session as usual.
  template <class F>
  handle<Key, Value> prepare(unsigned index, F&& finish) {
    static_assert(std::is_nothrow_invocable_v<std::decay_t<F>&, completion>,
                  "completion must accept ikea::ht::completion and be noexcept");
    auto& worker = team.at(index);
    detail::Worker::Call guard(worker);
    auto s = std::make_shared<detail::Listener<std::decay_t<F>>>(worker, std::forward<F>(finish));
    team.store.sessions.fetch_add(1, std::memory_order_relaxed);
    return handle<Key, Value>(std::move(s));
  }
  /// On a team, serve at most one incoming wave and one reply or grouped
  /// delivery. A local worker can run a queued tail and one scan fragment.
  /// Both paths finish at most one closed session. Callbacks run here on
  /// the producer's driver. Return whether this call did work. False can
  /// mean waiting for a peer. Drive every mutable worker until all producers
  /// have stopped submitting and pending() is zero.
  bool progress(unsigned worker = 0) { return team.progress(worker); }
  /// Assist a bounded amount of storage work on this worker. Returns
  /// whether it did work. Drive all workers to settle a table. Also retries
  /// a stalled automatic step and propagates errors. This does not deliver
  /// replies or finish sessions.
  bool maintain(unsigned worker = 0) { return team.maintain(worker); }
  /// At a quiescent boundary, check for unfinished storage work.
  /// Completion of every session does not imply settlement.
  bool settled() const noexcept { return team.settled(); }
  /// All open or completing sessions. Coordinate producer startup before using
  /// zero as a team exit condition. A frozen reader can finish independently.
  std::size_t pending() const noexcept {
    return team.store.sessions.load(std::memory_order_acquire);
  }
  /// Committed entries. Inspect at a quiescent boundary or after freezing.
  std::size_t size() const noexcept { return team.store.size(); }
  /// Inspect storage, workers and traffic at a synchronized boundary.
  /// Walks the regions and their overflow banks, including a migrating source.
  statistics stats() const { return team.stats(); }
};
}  // namespace ikea::ht
