// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>

namespace ikea::ht {
struct config {
  /// Expected live entries. Initial storage is chosen on the first write.
  std::size_t initial_capacity = 0;
  /// Public placement seed. Zero selects a fresh seed.
  std::uint64_t seed = 0;
  /// Maximum simultaneous probes. Affects execution, not submission.
  unsigned probe_width = 256;
  /// Mutable owners, each driven by one application worker. A single
  /// worker routes locally and allocates no transport.
  unsigned workers = 1;
  /// Rows per box and credits per (producer, owner) pair.
  unsigned box_capacity = 128, credits = 4;
  /// Upper bound on requested transport bytes for each mutable team.
  std::size_t transport_budget = std::size_t{256} << 20;
};

struct completion {
  std::size_t submitted = 0, processed = 0, delivered = 0;
  std::exception_ptr execution_error, callback_error;
  /// A traversal lost its position to a write or storage change. Keep
  /// previously delivered rows only if a partial traversal is acceptable.
  bool scan_interrupted = false;
  explicit operator bool() const noexcept {
    return processed == submitted && !execution_error && !callback_error && !scan_interrupted;
  }
};

/// Indexed answer to a read or the prior state before an edit.
template <class Key, class Value = void>
struct result {
  std::size_t index;
  Key key;
  bool found;
  Value value;
};

template <class Key>
struct result<Key, void> {
  std::size_t index;
  Key key;
  bool found;
};

struct statistics {
  std::size_t storage_bytes = 0, ctrl_bytes = 0, overflow_bytes = 0, overflow_entries = 0;
  std::size_t capacity = 0, worker_bytes = 0;
  std::size_t transport_bytes = 0, retiring_transport_bytes = 0;
  std::size_t boxes = 0, waits = 0;
  /// Within this team, reads saved by grouping and sampling decisions.
  std::size_t avoided = 0, observations = 0;
  /// Active reconstruction storage, included in transport_bytes.
  std::size_t reconstruction_bytes = 0;
  std::size_t key_exceptions = 0, value_exceptions = 0;
  std::size_t source_entries = 0;
  unsigned regions = 0, stalled_workers = 0;
  bool half = false, migrating = false;
  unsigned key_bytes = 0, value_bytes = 0;
  std::size_t bytes() const noexcept {
    return storage_bytes + worker_bytes + transport_bytes + retiring_transport_bytes;
  }
};

namespace op {
struct read {};
struct assign {};
struct edit {};
struct fold {};
struct remove {};
struct traverse {};
inline constexpr read get;
inline constexpr assign set;
inline constexpr edit modify;
inline constexpr fold combine;
inline constexpr remove erase;
inline constexpr traverse scan;
}  // namespace op
enum class modify_action { keep, erase };
}  // namespace ikea::ht
