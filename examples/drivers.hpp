// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <exception>
#include <future>
#include <ikea/ht.hpp>
#include <thread>
#include <utility>
#include <vector>

namespace example {
// One application thread drives each owner. Keep referenced outputs alive
// until drive returns, including when a producer throws. The producer may
// stop submitting early, but its owner must keep working through drain.
template <class Thread = std::thread, class Table, class Submit>
std::vector<ikea::ht::completion> drive(Table& table, Submit submit) {
  const unsigned n = table.workers();
  std::vector<ikea::ht::completion> results(n);
  std::vector<std::exception_ptr> errors(n);
  std::promise<bool> gate;
  const auto start = gate.get_future().share();
  std::atomic<unsigned> remaining{n};
  std::atomic<bool> stop = false;

  auto run = [&](unsigned i) {
    if (!start.get())
      return;
    try {
      auto h = table.prepare(i, [&, i](auto c) noexcept { results[i] = c; });
      submit(i, h, std::as_const(stop));
      h.close();
    } catch (...) {
      // Unwinding closes a handle that has accepted work.
      errors[i] = std::current_exception();
      stop = true;
    }
    --remaining;
    while (remaining.load() || table.pending())
      if (!table.progress(i))
        std::this_thread::yield();
  };

  // With an existing pool, reserve all n slots before letting anyone submit.
  std::vector<Thread> peers;
  peers.reserve(n - 1);
  try {
    for (unsigned i = 1; i < n; ++i)
      peers.emplace_back(run, i);
  } catch (...) {
    gate.set_value(false);
    for (auto& peer : peers)
      peer.join();
    throw;
  }
  gate.set_value(true);
  run(0);
  for (auto& peer : peers)
    peer.join();
  for (auto error : errors)
    if (error)
      std::rethrow_exception(error);
  return results;
}
}  // namespace example
