// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <exception>
#include <functional>
#include <memory>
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
    if (!s || s->closed())
      throw std::logic_error("binding requires an open IkeaHT handle");
    return s->producer;
  }
  Registration(const std::shared_ptr<Session>& token, bool writes)
      : session(token), guard(checked(token)) {
    if (writes && session->producer.owner.store.frozen)
      throw std::logic_error("cannot bind an edit on a frozen table");
  }
  Command* attach(std::unique_ptr<Command> op) noexcept {
    // A callable constructor can discard the handle during setup.
    if (session->phase == Session::Phase::done)
      return nullptr;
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
#if defined(_MSC_VER) || !__has_cpp_attribute(no_unique_address)
  Edit edit;
  Result visitor;
#else
  [[no_unique_address]] Edit edit;
  [[no_unique_address]] Result visitor;
#endif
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
    static_assert(!std::is_invocable_v<const Edit&, K, bool, V, Args...>,
                  "modify and combine require a writable value reference (V& or auto&)");
    auto value = object<V>(before.value);
    using R = std::invoke_result_t<const Edit&, K, bool, V&, Args...>;
    if constexpr (std::is_same_v<R, modify_action>) {
      if (std::invoke(edit, std::move(key), bool(before.found), value, std::move(args)...) ==
          modify_action::erase)
        return {};
    } else {
      static_assert(std::is_void_v<R>, "a map modifier returns void or modify_action");
      std::invoke(edit, std::move(key), bool(before.found), value, std::move(args)...);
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
  void apply(Owner& owner, Wave w, Failures& failures) const override {
    if constexpr (traversal) {
      std::terminate();
    } else if constexpr (std::is_same_v<Action, op::get_t>) {
      owner.read(w);
    } else if constexpr (std::is_same_v<Action, op::set_t>) {
      owner.write<reporting>(w, assigned, failures, AssignmentEdit{set ? nullptr : w.values});
    } else if constexpr (std::is_same_v<Action, op::erase_t>) {
      owner.write<reporting>(w, false, failures, Erasure{});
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
      owner.write<reporting>(w, assigned, failures, change);
    }
  }

  unsigned visit(Wave w, index_type base, const index_type* positions,
                 const uint8_t* from) noexcept override {
    if constexpr (reporting) {
      auto& state = session.status;
      auto mix = session.producer.owner.store.mix;
      for (unsigned i = 0; i < w.size; ++i) {
        try {
          auto j = i;
          if constexpr (std::is_same_v<Action, op::get_t>)
            if (from)
              j = from[i];
          auto key = object<K>(traversal && Wave::scan_keys ? w.codes[j] : mix.key(w.codes[j]));
          auto index = traversal ? base : positions ? positions[i] : base + i;
          auto row = [&] {
            if constexpr (set)
              return result<K>{index, key, traversal || w.found[j]};
            else
              return result<K, V>{index, key, traversal || w.found[j], object<V>(w.values[j])};
          }();
          using R = std::invoke_result_t<Result&, result<K, V>>;
          if constexpr (!traversal) {
            std::invoke(visitor, std::move(row));
          } else if constexpr (std::is_same_v<R, scan_action>) {
            if (visitor(std::move(row)) == scan_action::stop) {
              session.stopping = true;
              return i + 1;
            }
          } else {
            static_assert(std::is_void_v<R>, "a scan visitor returns void or scan_action");
            visitor(std::move(row));
          }
        } catch (...) {
          if (!state.callback_error)
            state.callback_error = std::current_exception();
        }
      }
    }
    return w.size;
  }
};
}  // namespace ikea::ht::detail
