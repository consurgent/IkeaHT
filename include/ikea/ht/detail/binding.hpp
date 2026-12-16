// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <exception>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "../types.hpp"
#include "execute.hpp"
#include "owner.hpp"
#include "session.hpp"
#include "wave.hpp"
#include "word.hpp"
#include "worker.hpp"

namespace ikea::ht::detail {
// A callable's constructor may move or close the originating handle.
// Retain the session and exclude re-entry until the command is fully
// constructed. Keep this admission protocol common to every visitor.
struct Registration {
  std::shared_ptr<Session> session;
  Worker::Call guard;

  static Worker& checked(const std::shared_ptr<Session>& s) {
    if (!s)
      throw std::logic_error("binding on an empty handle");
    s->check();
    return s->producer;
  }
  Registration(const std::shared_ptr<Session>& token, bool writes)
      : session(token), guard(checked(token)) {
    if (writes && session->producer.owner.store.frozen)
      throw std::logic_error("cannot bind an edit on a frozen table");
  }
  Command* attach(std::unique_ptr<Command> op) noexcept {
    auto* command = op.get();
    op->next = std::move(session->commands);
    session->commands = std::move(op);
    return command;
  }
};

struct Silent {};
template <class V, class Action>
inline constexpr bool has_operand = !std::is_void_v<V> && (std::is_same_v<Action, op::set_t> ||
                                                           std::is_same_v<Action, op::combine_t>);

template <class K, class V, class Action, class Edit, class Result>
class Operation final : public Command {
  [[no_unique_address]] Edit edit;
  [[no_unique_address]] Result visitor;
  static constexpr Reply response() {
    if constexpr (std::is_same_v<Action, op::scan_t>)
      return Reply::scan;
    if constexpr (std::is_same_v<Action, op::get_t>)
      return Reply::lookup;
    return std::is_same_v<Result, Silent> ? Reply::receipt : Reply::previous;
  }
  static constexpr bool reporting = response() != Reply::receipt;
  static_assert(!reporting || std::is_invocable_v<Result&, result<K, V>>,
                "a result visitor must accept ikea::ht::result<Key, Value>");
  static constexpr bool set = std::is_void_v<V>;
  static constexpr bool fold = std::is_same_v<Action, op::combine_t>;

  template <class... Args>
  Answer update(K key, Answer before, Args... args) const noexcept {
    static_assert(std::is_nothrow_invocable_v<const Edit&, K, bool, V&, Args...>,
                  "a modifier must be const-invocable and noexcept");
    auto value = object<V>(before.value);
    using R = std::invoke_result_t<const Edit&, K, bool, V&, Args...>;
    if constexpr (std::is_void_v<R>)
      std::invoke(edit, std::move(key), bool(before.found), value, std::move(args)...);
    else {
      static_assert(std::is_same_v<R, modify_action>, "a modifier returns void or modify_action");
      if (std::invoke(edit, std::move(key), bool(before.found), value, std::move(args)...) ==
          modify_action::erase)
        return {};
    }
    return {bits(value), true};
  }

  static constexpr bool assigned = has_operand<V, Action>;
  static constexpr bool traversal = response() == Reply::scan;

 public:
  static constexpr bool writes = response() == Reply::receipt || response() == Reply::previous;
  template <class E, class F>
  Operation(Session& s, E&& e, F&& f)
      : Command(s, response(), assigned), edit(std::forward<E>(e)), visitor(std::forward<F>(f)) {}

 private:
  void apply(Owner& owner, Wave w, unsigned& done) const override {
    if constexpr (traversal) {
      std::terminate();
    } else if constexpr (std::is_same_v<Action, op::get_t>) {
      owner.read(w);
      done = w.size;
    } else if constexpr (std::is_same_v<Action, op::set_t>) {
      owner.write<reporting>(w, assigned, done, AssignmentEdit{set ? nullptr : w.values});
    } else if constexpr (std::is_same_v<Action, op::erase_t>) {
      owner.write<reporting>(w, false, done, Erasure{});
    } else {
      auto change = [&](unsigned i, Answer previous) noexcept -> Answer {
        auto key = object<K>(owner.store.mix.key(w.codes[i]));
        if constexpr (set) {
          static_assert(std::is_nothrow_invocable_r_v<bool, const Edit&, K, bool>,
                        "a set modifier must be nonthrowing and return membership");
          return {0, std::invoke(std::as_const(edit), std::move(key), bool(previous.found))};
        } else if constexpr (fold)
          return update(std::move(key), previous, object<V>(w.values[i]));
        else
          return update(std::move(key), previous);
      };
      owner.write<reporting>(w, assigned, done, change);
    }
  }

  void visit(Wave w, size_t base, const size_t* positions, const uint8_t* from) noexcept override {
    if constexpr (reporting) {
      auto& state = session.status;
      auto mix = session.producer.owner.store.mix;
      for (unsigned i = 0; i < w.size; ++i) {
        try {
          auto j = i;
          if constexpr (std::is_same_v<Action, op::get_t>)
            if (from)
              j = from[i];
          auto key = object<K>(mix.key(w.codes[j]));
          auto index = traversal ? base : positions ? positions[i] : base + i;
          if constexpr (set)
            std::invoke(visitor, result<K>{index, key, bool(w.found[j])});
          else
            std::invoke(visitor,
                        result<K, V>{index, key, bool(w.found[j]), object<V>(w.values[j])});
        } catch (...) {
          if (!state.callback_error)
            state.callback_error = std::current_exception();
        }
      }
    }
  }
};

/// Copyable reference to a bound operation. All copies use the same
/// callable and sequence of indices. Closing the handle invalidates
/// submissions through every copy, including empty spans.
template <class K, class Value, class Action>
class Binding {
  using V = std::conditional_t<std::is_void_v<Value>, byte, Value>;
  static constexpr bool assigned = has_operand<Value, Action>;
  static constexpr bool traversal = std::is_same_v<Action, op::scan_t>;
  std::shared_ptr<Session> token;
  Command* op;
  size_t issue(std::span<const K> keys, std::span<const V> values) const {
    token->check();
    if constexpr (assigned)
      if (keys.size() != values.size())
        throw std::invalid_argument("key and value counts differ");
    return token->producer.submit(*op, keys, values);
  }

 public:
  Binding(std::shared_ptr<Session> s, Command* op) : token(std::move(s)), op(op) {}
  // An alias has no empty state. Moving it also leaves the source usable.
  Binding(const Binding&) noexcept = default;
  Binding& operator=(const Binding&) noexcept = default;
  /// Submit a traversal. All rows use the returned index.
  size_t operator()() const
    requires(traversal)
  {
    token->check();
    return token->producer.traverse(*op);
  }
  /// Queue one key and return its index within the handle.
  size_t operator()(const K& key) const
    requires(!assigned && !traversal)
  {
    return Worker::append<false>(*token, op, bits(key), 0);
  }
  /// Submit consecutive keys and return the first index. Borrow the
  /// keys only during this call. An empty span returns the next index.
  size_t operator()(std::span<const K> keys) const
    requires(!assigned && !traversal)
  {
    return issue(keys, {});
  }
  /// Queue one key and operand and return the request index.
  size_t operator()(const K& key, const V& value) const
    requires(assigned)
  {
    return Worker::append<true>(*token, op, bits(key), bits(value));
  }
  /// Submit paired columns and return the first index. The inputs are
  /// borrowed during the call. Unequal lengths throw invalid_argument.
  size_t operator()(std::span<const K> keys, std::span<const V> values) const
    requires(assigned)
  {
    return issue(keys, values);
  }
};
}  // namespace ikea::ht::detail
