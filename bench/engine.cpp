// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include "engine.hpp"

#include <atomic>
#include <barrier>
#include <ikea/ht.hpp>

#include "selection.hpp"

namespace lab {
namespace ht = ikea::ht;
struct Library::Data {
  ht::table<Word, Word> table;
  unsigned readers;
  std::unique_ptr<std::barrier<>> review;
  bool settled = false;
  alignas(64) std::atomic<unsigned> producing{};
  ht::completion execute(unsigned worker, auto submit) {
    auto h = table.prepare(worker);
    submit(h);
    h.close();
    if (table.workers() == 1 || table.frozen()) {
      while (!h.done())
        table.progress(worker);
    } else {
      // Mutable owners must keep serving even after their own results arrive.
      producing.fetch_sub(1, std::memory_order_acq_rel);
      while (producing.load(std::memory_order_acquire) || table.pending())
        table.progress(worker);
    }
    auto status = h.outcome();
    if (!status)
      throw std::runtime_error("incomplete IkeaHT operation");
    return status;
  }
  Data(ht::config c, unsigned count) : table(c), readers(count) {
    if (count > 1)
      review = std::make_unique<std::barrier<>>(count);
  }
};
Library::~Library() = default;
unsigned Library::workers() const {
  return data->table.workers();
}

Library::Library(Word seed, unsigned workers, size_t reserve, unsigned capacity, unsigned credits,
                 unsigned probes)
    : data(new Data({.initial_capacity = reserve,
                     .seed = seed,
                     .probe_width = probes,
                     .workers = workers,
                     .box_capacity = capacity,
                     .credits = credits},
                    workers)) {}
bool Library::freeze() {
  return data->table.freeze(data->readers);
}
void Library::start() {
  data->producing.store(data->table.workers(), std::memory_order_relaxed);
}
void Library::run(Job job, unsigned worker, std::span<const Word> keys,
                  std::span<const Word> values, Word* out, unsigned window) {
  auto status = data->execute(worker, [&](auto& handle) {
    auto windows = [&](auto binding) {
      if (window == 1) {
        for (auto key : keys)
          binding(key);
      } else {
        for (size_t j = 0; j < keys.size(); j += window)
          binding(keys.subspan(j, std::min<size_t>(window, keys.size() - j)));
      }
    };
    if (job == Job::build) {
      auto set = handle.bind(ht::op::set);
      if (window == 1) {
        for (size_t j = 0; j < keys.size(); ++j)
          set(keys[j], values[j]);
      } else
        for (size_t j = 0; j < keys.size(); j += window) {
          auto n = std::min<size_t>(window, keys.size() - j);
          set(keys.subspan(j, n), values.subspan(j, n));
        }
    } else if (job == Job::count)
      windows(handle.bind(ht::op::modify, [](Word, bool, Word& v) noexcept { ++v; }));
    else
      windows(handle.bind(ht::op::get, [out](const auto& r) noexcept { out[r.index] = r.value; }));
  });
  if (status.processed != keys.size() || status.delivered != (job == Job::lookup ? keys.size() : 0))
    throw std::runtime_error("IkeaHT caller did not deliver the expected completions");
}
Total Library::join(unsigned worker, Selection column) {
  Total result;
  auto status = data->execute(worker, [&](auto& h) {
    auto get = h.bind(ht::op::get, [&](auto r) noexcept { result.add(r.value); });
    column.submit(get);
  });
  if (status.delivered != status.submitted)
    throw std::runtime_error("incomplete join");
  return result;
}
void Library::enumerate(unsigned worker, Counts& output) {
  data->execute(worker, [&](auto& h) {
    if (!worker)
      h.bind(ht::op::scan, [&](auto r) { output.emplace_back(r.key, r.value); })();
  });
}
Library::Stats Library::stats() const {
  auto s = data->table.stats();
  return {s.bytes(),
          s.transport_bytes,
          s.boxes,
          s.waits,
          data->table.size(),
          s.retiring_transport_bytes,
          Storage::describe(s),
          s.avoided,
          s.observations,
          s.reconstruction_bytes};
}
size_t Library::settle(unsigned w) {
  size_t steps = 0;
  // An owner can run out of work before the last acknowledgement
  // admits the next generation. Inspect settlement only between rounds.
  if (data->review && !data->table.frozen()) {
    do {
      while (data->table.maintain(w))
        ++steps;
      data->review->arrive_and_wait();
      if (!w)
        data->settled = data->table.settled();
      data->review->arrive_and_wait();
    } while (!data->settled);
    return steps;
  }
  while (data->table.maintain(w))
    ++steps;
  return steps;
}
}  // namespace lab
