// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "worker.hpp"

namespace ikea::ht::detail {
struct Silent {};

template <class K, class V, class Action, class Edit, class Result>
class Operation final : public Command {
  [[no_unique_address]] Edit edit;
  [[no_unique_address]] Result visitor;
  static constexpr bool reporting = !std::is_same_v<Result, Silent>;
  static constexpr bool set = std::is_void_v<V>;
  static constexpr bool fold = std::is_same_v<Action, op::fold>;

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

 public:
  static constexpr bool assigned = !set && (std::is_same_v<Action, op::assign> || fold);
  template <class E, class F>
  Operation(Session& s, E&& e, F&& f)
      : Command(s), edit(std::forward<E>(e)), visitor(std::forward<F>(f)) {}

  static constexpr bool traversal = std::is_same_v<Action, op::traverse>;
  void apply(Worker& worker, Wave w, unsigned& done) const override {
    auto& store = worker.store;
    if constexpr (traversal) {
      std::terminate();
    } else if constexpr (std::is_same_v<Action, op::read>) {
      if (store.current)
        worker.reader.read(*store.current, w);
      else
        for (unsigned i = 0; i < w.size; ++i)
          w.answer(i, {});
      done = w.size;
    } else {
      auto& g = store.start(w, assigned);
      auto change = [&](unsigned i, Answer previous) noexcept -> Answer {
        if constexpr (std::is_same_v<Action, op::assign>) {
          if constexpr (set)
            return {0, true};
          else
            return {w.values[i], true};
        } else if constexpr (std::is_same_v<Action, op::remove>)
          return {};
        else {
          auto key = object<K>(store.mix.key(w.codes[i]));
          if constexpr (set) {
            static_assert(std::is_nothrow_invocable_r_v<bool, const Edit&, K, bool>,
                          "a set modifier must be nonthrowing and return membership");
            return {0, std::invoke(std::as_const(edit), std::move(key), bool(previous.found))};
          } else if constexpr (fold)
            return update(std::move(key), previous, object<V>(w.values[i]));
          else
            return update(std::move(key), previous);
        }
      };
      ++worker.version;
      worker.writer.write<reporting>(g, w, store.count, done, change);
    }
  }

  void deliver(Wave w, size_t base, const size_t* positions) noexcept override {
    if constexpr (reporting) {
      auto& state = session.status;
      auto mix = session.producer.store.mix;
      state.delivered += w.size;
      for (unsigned i = 0; i < w.size; ++i) {
        try {
          auto key = object<K>(mix.key(w.codes[i]));
          auto index = traversal ? base : positions ? positions[i] : base + i;
          if constexpr (set)
            std::invoke(visitor, result<K>{index, key, bool(w.found[i])});
          else
            std::invoke(visitor,
                        result<K, V>{index, key, bool(w.found[i]), object<V>(w.values[i])});
        } catch (...) {
          if (!state.callback_error)
            state.callback_error = std::current_exception();
        }
      }
    }
  }
};

// The token outlives the command after completion. Check it before
// dereferencing the worker or the callable, even for an empty span.
template <class K, class Value, class Op>
class Binding {
  using V = std::conditional_t<std::is_void_v<Value>, byte, Value>;
  std::shared_ptr<Session> token;
  Op* op;
  size_t issue(std::span<const K> keys, std::span<const V> values) const {
    token->check();
    if constexpr (Op::assigned)
      if (keys.size() != values.size())
        throw std::invalid_argument("key and value counts differ");
    return token->producer.submit(*op, keys, values);
  }

 public:
  Binding(const std::shared_ptr<Session>& s, Op* op) : token(s), op(op) {}
  size_t operator()() const
    requires(Op::traversal)
  {
    token->check();
    return token->producer.traverse(*op);
  }
  size_t operator()(const K& key) const
    requires(!Op::assigned && !Op::traversal)
  {
    token->check();
    return token->producer.append<false>(*op, bits(key), 0);
  }
  size_t operator()(std::span<const K> keys) const
    requires(!Op::assigned && !Op::traversal)
  {
    return issue(keys, {});
  }
  size_t operator()(const K& key, const V& value) const
    requires(Op::assigned)
  {
    token->check();
    return token->producer.append<true>(*op, bits(key), bits(value));
  }
  size_t operator()(std::span<const K> keys, std::span<const V> values) const
    requires(Op::assigned)
  {
    return issue(keys, values);
  }
};
}  // namespace ikea::ht::detail
