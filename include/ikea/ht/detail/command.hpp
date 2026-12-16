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

 public:
  static constexpr bool assigned = std::is_same_v<Action, op::assign>;
  template <class E, class F>
  Operation(Session& s, E&& e, F&& f)
      : Command(s), edit(std::forward<E>(e)), visitor(std::forward<F>(f)) {}

  void execute(Worker& worker, Wave w, size_t base) noexcept override {
    auto& store = worker.store;
    auto& state = session.status;
    unsigned done = 0;
    try {
      if constexpr (std::is_same_v<Action, op::read>) {
        if (store.current)
          worker.reader.read(*store.current, w);
        else
          for (unsigned i = 0; i < w.size; ++i)
            w.answer(i, {});
        done = w.size;
      } else {
        auto& g = store.start(w, assigned);
        auto change = [&](unsigned i, Answer previous) noexcept -> Answer {
          if constexpr (assigned)
            return {w.values[i], true};
          else if constexpr (std::is_same_v<Action, op::remove>)
            return {};
          else {
            static_assert(std::is_nothrow_invocable_v<const Edit&, K, bool, V&>,
                          "a modifier must be const-invocable and noexcept");
            auto key = object<K>(store.mix.key(w.codes[i]));
            auto value = object<V>(previous.value);
            using R = std::invoke_result_t<const Edit&, K, bool, V&>;
            if constexpr (std::is_void_v<R>)
              std::invoke(std::as_const(edit), std::move(key), bool(previous.found), value);
            else {
              static_assert(std::is_same_v<R, modify_action>,
                            "a modifier returns void or modify_action");
              if (std::invoke(std::as_const(edit), std::move(key), bool(previous.found), value) ==
                  modify_action::erase)
                return {};
            }
            return {bits(value), true};
          }
        };
        worker.writer.write<reporting>(g, w, store.count, done, change);
      }
    } catch (...) {
      if (!state.execution_error)
        state.execution_error = std::current_exception();
    }
    state.processed += done;
    if constexpr (reporting) {
      state.delivered += done;
      for (unsigned i = 0; i < done; ++i) {
        try {
          std::invoke(visitor, result<K, V>{base + i, object<K>(store.mix.key(w.codes[i])),
                                            bool(w.found[i]), object<V>(w.values[i])});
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
template <class K, class V, class Op>
class Binding {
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
  size_t operator()(const K& key) const
    requires(!Op::assigned)
  {
    token->check();
    return token->producer.append<false>(*op, bits(key), 0);
  }
  size_t operator()(std::span<const K> keys) const
    requires(!Op::assigned)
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
