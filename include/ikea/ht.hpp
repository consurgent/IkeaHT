// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "ht/detail/layout.hpp"
#include "ht/detail/operation.hpp"
#include "ht/detail/session.hpp"
#include "ht/detail/store.hpp"
#include "ht/detail/team.hpp"
#include "ht/detail/word.hpp"
#include "ht/detail/worker.hpp"
#include "ht/span.hpp"   // IWYU pragma: export
#include "ht/types.hpp"  // IWYU pragma: export

namespace ikea::ht {
// Keep the public constrained declarations in C++20. In C++17 the class
// bodies check payloads and enable_if selects the valid overloads.
#if IKEAHT_CXX20
#define IKEAHT_KEY detail::Payload
#define IKEAHT_VALUE detail::ValueType
#else
#define IKEAHT_KEY class
#define IKEAHT_VALUE class
#endif

template <IKEAHT_KEY Key, IKEAHT_VALUE Value>
class table;

/// A copy of a mutable team's routing rule. It owns no storage and
/// can be shared across threads or kept after the table is gone.
/// Use it to place upstream work. Every handle still accepts any key.
template <IKEAHT_KEY Key>
class routing {
  static_assert(detail::payload<Key>, "unsupported IkeaHT payload");
  template <IKEAHT_KEY K, IKEAHT_VALUE V>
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
#if IKEAHT_CXX20
  bool operator==(const routing&) const = default;
#else
  constexpr bool operator==(const routing& other) const noexcept {
    return mix == other.mix && placement == other.placement;
  }
  constexpr bool operator!=(const routing& other) const noexcept { return !(*this == other); }
#endif
};

/// A copyable callable returned by handle::bind. The operation fixes
/// its inputs. Pass a key, a key and operand, or no arguments for a scan.
/// Copies share one callback and index sequence. They can outlive the
/// handle. Use closed() to check for closure from a callback. Submitting
/// after close or reentering a worker terminates. The calls themselves
/// are nonthrowing. Argument construction happens before the call.
template <class Action, IKEAHT_KEY... Columns>
class binding {
  static_assert((detail::payload<Columns> && ...), "unsupported IkeaHT payload");
  template <IKEAHT_KEY, IKEAHT_VALUE>
  friend class handle;
  std::shared_ptr<detail::Session> session;
  detail::Command* command;

  binding(std::shared_ptr<detail::Session> s, detail::Command* cmd)
      : session(std::move(s)), command(cmd) {}

 public:
  /// Make an alias. Moving a binding also leaves the original usable.
  binding(const binding&) noexcept = default;
  /// Replace this alias. Previously submitted requests still run.
  binding& operator=(const binding&) noexcept = default;
  /// True once the handle stops accepting work, including closure from
  /// a callback. Check on the producer between calls. Delivery can continue.
  [[nodiscard]] bool closed() const noexcept { return session->closed(); }
  /// Submit one request and return its index within the handle, or
  /// no_index on exhaustion. A result may arrive during this call or
  /// later. Prepare its destination first. Call a scan with no arguments
  /// for the whole table.
  index_type operator()(const Columns&... row) const noexcept {
    if constexpr (sizeof...(Columns) == 0)
      return (*this)(scan_scope::all);
    else
      return detail::Worker::append<sizeof...(Columns) == 2>(*session, command,
                                                             detail::bits(row)...);
  }
  /// Queue a scan. Its index is shared by every row. To divide a traversal,
  /// finish all producers' edits, then submit scan_scope::partition once
  /// per worker. Stopping one partition leaves the others running.
#if IKEAHT_CXX20
  index_type operator()(scan_scope scope) const noexcept
    requires(sizeof...(Columns) == 0)
#else
  template <std::size_t N = sizeof...(Columns),
            std::enable_if_t<(N == sizeof...(Columns) && N == 0), int> = 0>
  index_type operator()(scan_scope scope) const noexcept
#endif
  {
    session->check();
    return session->producer.traverse(*command, scope);
  }
  /// Submit columns and return the first index. Inputs must stay valid
  /// and unchanged until return, including during callbacks. Results can
  /// arrive during or after the call. Unequal lengths or too few indices
  /// reject the whole call, return no_index and fail the completion.
  /// Empty columns return the next index without consuming it.
#if IKEAHT_CXX20
  index_type operator()(std::span<const Columns>... columns) const noexcept
    requires(sizeof...(Columns) > 0)
#else
  template <std::size_t N = sizeof...(Columns),
            std::enable_if_t<(N == sizeof...(Columns) && N > 0), int> = 0>
  index_type operator()(span<const Columns>... columns) const noexcept
#endif
  {
    session->check();
    return session->producer.submit(*command, columns...);
  }
};

/// A move-only sequence of submissions driven by one producer. Bind once
/// and call the returned object with individual requests or spans. Requests
/// on the same key execute in submission order within this handle. Results
/// can arrive in any order, including during another submission.
///
/// Each bind can throw during allocation or callable construction. The
/// session owns its decayed callables until just before completion. Keep
/// referenced objects alive through completion. Copies of the binding
/// share those callables and may outlive the closed handle. Binding on
/// a closed or moved-from handle or binding an edit on a frozen table
/// throws std::logic_error. Submitting after close terminates.
/// A producer callback may close a handle on its own producer.
/// Reentering that worker to drive more work terminates.
///
/// Bindings return the first index assigned by a call. Spans borrow their
/// inputs until return and leave completion to the caller. Submission may
/// wait for a peer to supply a transport credit. Throwing result visitors
/// are recorded in completion::callback_error and delivery continues.
/// Check the completion even if all submissions returned valid indices.
template <IKEAHT_KEY Key, IKEAHT_VALUE Value = void>
class handle {
  static_assert(detail::payload<Key>, "unsupported IkeaHT key type");
  static_assert(detail::payload<Value> || std::is_same_v<Value, void>,
                "unsupported IkeaHT value type");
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
    if constexpr (std::is_same_v<Action, op::scan_t>)
      return binding<Action>(std::move(pending.session), command);
    else if constexpr (detail::has_operand<Value, Action>)
      return binding<Action, Key, Value>(std::move(pending.session), command);
    else
      return binding<Action, Key>(std::move(pending.session), command);
  }

 public:
  /// Transfer admission. Existing bindings still address the same sequence.
  handle(handle&&) = default;
  /// Release the old sequence as on destruction, then take the new one.
  handle& operator=(handle&& other) noexcept {
    if (this != &other) {
      detail::Worker::release(token);
      token = std::move(other.token);
    }
    return *this;
  }
  /// Drop an unused, open handle without notification. Once a request
  /// has been accepted, destruction closes without waiting. The producer
  /// must still drive completion and keep callback references alive.
  ~handle() { detail::Worker::release(token); }
  /// End submission without waiting or calling user code. Keep driving
  /// progress and keep callback references alive until done(). A submission
  /// already in progress finishes its admitted input. Close publishes partial
  /// boxes. A local tail can run later. Repeated calls are harmless.
  void close() noexcept {
    if (token && !token->closed())
      token->producer.close(token);
  }
  /// On the producer, true after delivery and any finish callback return.
  /// False for an open, unfinished or moved-from handle.
  [[nodiscard]] bool done() const noexcept {
    return token && token->phase == detail::Session::Phase::done;
  }
  /// Copy this handle's final counts and errors. Test the returned completion
  /// for success. Calling before done() is true terminates.
  [[nodiscard]] completion outcome() const noexcept {
    if (!done())
      detail::contract_violation("outcome requires a completed handle");
    return token->status;
  }

  /// Bind a lookup. Call the binding with a key or a span of keys.
  /// The producer invokes f(result<Key, Value>) for hits and misses, in
  /// any order. Use result.index to place answers. Keep captured references
  /// alive until completion. A visitor exception is recorded in outcome().
  template <class F>
  auto bind(op::get_t, F&& f) {
    return install<op::get_t>(detail::Silent{}, std::forward<F>(f));
  }
  /// Visit entries in unspecified order. Call the binding without arguments
  /// for all entries, or with scan_scope::partition for this worker's share.
  /// Each result carries the scan's index. Return void to enumerate or use
  /// scan_action::next and scan_action::stop to search. Stop affects just
  /// this request. A later submission can advance an unfinished traversal.
  ///
  /// For exact coverage, finish all writers on all workers first and keep
  /// the table stable. Concurrent edits can invalidate a cursor even when
  /// another owner found a match. Keep driving and check the final outcome.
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
  /// zero bits on a miss. Take the value as V& or auto&. Return void to
  /// store the value or a modify_action to choose membership.
  /// Sets pass (key, found) and use the returned bool as the new membership.
  /// The optional producer visitor receives the state before the edit.
  template <class E, class F = detail::Silent>
  auto bind(op::modify_t, E&& edit, F&& f = {}) {
    return install<op::modify_t>(std::forward<E>(edit), std::forward<F>(f));
  }
  /// Like modify, with a separate map operand per request. Concurrent owners
  /// invoke the same const, nonthrowing edit(key, found, value&, operand).
  /// The value must be a writable lvalue reference. The operand is a copy.
  /// The optional producer visitor receives the prior state.
#if IKEAHT_CXX20
  template <class E, class F = detail::Silent>
    requires(!std::is_void_v<Value>)
#else
  template <class E, class F = detail::Silent, class V = Value,
            std::enable_if_t<!std::is_void_v<V> && std::is_same_v<V, Value>, int> = 0>
#endif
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
/// Use unqualified, trivially copyable types of at most eight bytes with
/// unique object representations, or a scalar floating-point type of that
/// size. The all-zero representation must be a valid map value.
///
/// The application drives the workers. Give each worker one exclusive
/// driver, including calls through its handles and bindings. Synchronize
/// all drivers before inspecting mutable storage or changing the team.
template <IKEAHT_KEY Key, IKEAHT_VALUE Value = void>
class table {
  static_assert(detail::payload<Key>, "unsupported IkeaHT key type");
  static_assert(detail::payload<Value> || std::is_same_v<Value, void>,
                "unsupported IkeaHT value type");
  detail::Team team;

  template <class Session, class... Args>
  handle<Key, Value> start(unsigned index, Args&&... args) {
    auto& worker = team.at(index);
    detail::Worker::Call guard(worker);
    auto s = std::make_shared<Session>(worker, std::forward<Args>(args)...);
    team.store.sessions.fetch_add(1, std::memory_order_relaxed);
    return handle<Key, Value>(std::move(s));
  }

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
      detail::contract_violation("destroying a table with unfinished sessions");
  }
  /// Number of independent contexts. Only one thread may drive each context.
  unsigned workers() const noexcept { return team.count(); }
  /// True while independent readers share read-only access to the table.
  bool frozen() const noexcept { return team.store.frozen; }
  /// Capture the current key-to-worker rule. May run alongside ordinary
  /// worker calls. Synchronize with all team changes. Growth preserves
  /// the rule. Recapture it after a change of team and discard it after
  /// freeze, when this call throws std::logic_error. Submissions always
  /// use the current rule, even when the producer used an older one.
  ikea::ht::routing<Key> routing() const {
    if (frozen())
      throw std::logic_error("a frozen table has no mutable owners");
    return ikea::ht::routing<Key>(team.store);
  }
  /// At a synchronized boundary replace mutable owners with independent
  /// readers. Returns false if sessions or maintenance remain. Finish all
  /// producers and drive maintain on every owner until settled() first.
  /// Worker zero retires the detached transport through progress or maintain.
  /// Entries stay in place. Allocation failure leaves the table unchanged.
  /// Zero readers throws std::invalid_argument. Repeating freeze succeeds
  /// only with the same reader count.
  [[nodiscard]] bool freeze(unsigned readers = 1) { return team.freeze(readers); }
  /// Replace frozen readers with mutable owners. Finish all sessions,
  /// synchronize all drivers and retire any detached transport first
  /// (maintain on worker zero). Returns false if the table is mutable,
  /// busy or writers exceeds max_shards(). Entries stay in place.
  /// Recapture routing() and drive every owner after success. Zero
  /// writers throws std::invalid_argument. A transport over budget throws
  /// std::length_error. Allocation failure leaves the table frozen.
  [[nodiscard]] bool unfreeze(unsigned writers = 1) { return team.install_writers(writers, true); }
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
  [[nodiscard]] bool resize_shards(unsigned n) { return team.install_writers(n, false); }
  /// Start a sequence on the given worker, defaulting to worker zero.
  /// Prepare and bind before submitting. Submission, close(), progress(),
  /// done() and outcome() are noexcept. Check outcome() on the producer
  /// after done() is true. Allocation can throw here. An invalid worker
  /// throws std::out_of_range. Setup alone creates no duty to drive progress
  /// if the handle is destroyed before accepting work or calling close().
  [[nodiscard]] handle<Key, Value> prepare(unsigned worker = 0) {
    return start<detail::Session>(worker);
  }
  /// Also request a nonthrowing finish(completion) notification on worker
  /// zero after the sequence closes. The handle still exposes outcome().
#if IKEAHT_CXX20
  template <class F>
    requires std::is_invocable_v<std::decay_t<F>&, completion>
#else
  template <class F, std::enable_if_t<std::is_invocable_v<std::decay_t<F>&, completion>, int> = 0>
#endif
  handle<Key, Value> prepare(F&& finish) {
    return prepare(0, std::forward<F>(finish));
  }
  /// Allocate a session on this producer. It calls finish(completion) once
  /// from progress after close and final delivery. The callable must be
  /// noexcept. Keep its references alive through notification. A bad index
  /// throws std::out_of_range. Allocation or construction of the callable
  /// can throw. Destroying an unused open handle discards the callback.
  template <class F>
  handle<Key, Value> prepare(unsigned index, F&& finish) {
    static_assert(std::is_nothrow_invocable_v<std::decay_t<F>&, completion>,
                  "completion must accept ikea::ht::completion and be noexcept");
    return start<detail::Listener<std::decay_t<F>>>(index, std::forward<F>(finish));
  }
  /// Advance this worker. False means this call did no work. A peer can
  /// still need service. Drive every mutable worker until all producers
  /// have finished submitting and pending() is zero. A frozen reader can
  /// stop when its own handles are done.
  ///
  /// Serve at most one incoming wave and one reply or grouped delivery.
  /// A local worker can run a queued tail and one scan fragment. Both
  /// paths finish at most one closed session on its producer's driver.
  /// An invalid worker or reentrant call terminates.
  bool progress(unsigned worker = 0) noexcept { return team.progress(worker); }
  /// Assist a bounded amount of storage work on this worker. Returns
  /// whether it did work. Drive all workers to settle a table. Also retries
  /// a stalled automatic step and propagates errors. An invalid worker
  /// throws std::out_of_range. Does not deliver replies or finish sessions.
  bool maintain(unsigned worker = 0) { return team.maintain(worker); }
  /// At a quiescent boundary, check for unfinished storage work.
  /// Completion of every session does not imply settlement.
  bool settled() const noexcept { return team.settled(); }
  /// Count open and completing sessions, including unused open handles.
  /// A zero count can precede another producer's first submission. Use it
  /// as a team exit condition only after all producers have closed.
  std::size_t pending() const noexcept {
    return team.store.sessions.load(std::memory_order_acquire);
  }
  /// Committed entries. Inspect at a quiescent boundary or after freezing.
  std::size_t size() const noexcept { return team.store.size(); }
  /// Inspect storage, workers and traffic at a synchronized boundary.
  /// Walks the regions and their overflow banks, including a migrating source.
  statistics stats() const { return team.stats(); }
};
#undef IKEAHT_KEY
#undef IKEAHT_VALUE
}  // namespace ikea::ht
