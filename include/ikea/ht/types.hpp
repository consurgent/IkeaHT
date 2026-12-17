// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>

namespace ikea::ht {
/// Source release of these headers. Use one version across the entire program.
inline constexpr std::string_view version = "0.2.0-rc.1";

/// Table construction options. Defaults create one local mutable worker.
struct config {
  /// Expected live entries. Storage is allocated on the first edit.
  /// A hint can reduce growth. It sets no limit on future insertions.
  std::size_t initial_capacity = 0;
  /// Public placement seed. Zero selects a fresh seed. A fixed seed
  /// does not specify overflow order, callback order or scan order.
  std::uint64_t seed = 0;
  /// Maximum probes per execution wave, 1 to 256. Submit any number of rows.
  unsigned probe_width = 256;
  /// Mutable owners, at least one. The application drives each exclusively.
  /// One worker executes locally and allocates no transport.
  unsigned workers = 1;
  /// Requests per shared-memory box, 1 to 256, independent of probe_width.
  unsigned box_capacity = 128;
  /// Boxes per producer and owner pair. At least two are required.
  unsigned credits = 4;
  /// Maximum requested transport bytes per mutable team, including
  /// reconstruction. Two teams can coexist until the old one retires.
  std::size_t transport_budget = std::size_t{256} << 20;
};

/// Final outcome available from handle::outcome() and passed once to
/// the optional finish callback. Failures do not roll back committed
/// work. Use handle::done() to test readiness. A default value
/// describes a successful empty sequence.
struct completion {
  /// Accepted requests across all bindings. A scan counts once.
  std::size_t submitted = 0;
  /// Successfully executed requests, including misses and silent edits.
  /// Other packets can succeed after one fails. This is not a retry offset.
  std::size_t processed = 0;
  /// Result callback invocations, including throws and individual scan rows.
  std::size_t delivered = 0;
  /// First execution failure observed by the producer, or null.
  std::exception_ptr execution_error;
  /// First result callback exception, or null. Delivery continues after a throw.
  std::exception_ptr callback_error;
  /// A scan lost its cursor to an edit or generation change. The rows
  /// already delivered may be incomplete. Discard them for an exact retry.
  bool scan_interrupted = false;
  /// True when all requests succeeded and no result callback threw.
  explicit operator bool() const noexcept {
    return processed == submitted && !execution_error && !callback_error && !scan_interrupted;
  }
};

/// A map answer, passed by value. For edits it describes the prior state.
template <class Key, class Value = void>
struct result {
  /// Zero-based index within this handle, shared by every row of one scan.
  std::size_t index;
  /// The requested key or the key of a visited entry.
  Key key;
  /// Whether the key was present. Always true for a scan.
  bool found;
  /// The stored value, or the all-zero representation on a miss.
  Value value;
};

/// A set answer. Membership before an edit is reported in found.
template <class Key>
struct result<Key, void> {
  /// Zero-based index within this handle, shared by every row of one scan.
  std::size_t index;
  /// The requested key or the key of a visited entry.
  Key key;
  /// Whether the key was present. Always true for a scan.
  bool found;
};

/// Snapshot at a quiescent boundary. Storage counts include a migrating
/// source. Geometry and field widths describe the destination. Traffic
/// and reduction counters start over when a new team is installed.
struct statistics {
  /// Requested bytes for generations, front arrays, regions and overflow banks.
  std::size_t storage_bytes = 0;
  /// Front ctrl bytes included in storage_bytes.
  std::size_t ctrl_bytes = 0;
  /// Back-yard allocations included in storage_bytes.
  std::size_t overflow_bytes = 0;
  /// Live back-yard records, including outliers and bucket spills.
  std::size_t overflow_entries = 0;
  /// Front slots before the load allowance. Zero before first allocation.
  std::size_t capacity = 0;
  /// Table and worker objects, including reserved space for retiring workers.
  std::size_t worker_bytes = 0;
  /// Active ports, boxes, payload arrays and reconstruction space.
  std::size_t transport_bytes = 0;
  /// Detached transport still awaiting reclamation by worker zero.
  std::size_t retiring_transport_bytes = 0;
  /// Boxes sent by this team. Scan continuations reuse the same box.
  std::size_t boxes = 0;
  /// Claims that waited on a full lane. Counts incidents, not polling turns.
  std::size_t waits = 0;
  /// Duplicate read requests answered by reconstruction.
  std::size_t avoided = 0;
  /// Read waves sampled while repetition detection was inactive.
  std::size_t observations = 0;
  /// Reconstruction storage included in transport_bytes.
  std::size_t reconstruction_bytes = 0;
  /// Live key suffixes outside their generation's packed interval.
  std::size_t key_outliers = 0;
  /// Live values outside their generation's packed interval.
  std::size_t value_outliers = 0;
  /// Entries yet to move from the source generation.
  std::size_t source_entries = 0;
  /// Contiguous front-yard ranges, each with a dedicated back yard.
  unsigned regions = 0;
  /// Workers whose automatic maintenance failed. Retry with maintain().
  unsigned stalled_workers = 0;
  /// True at the intermediate capacity between consecutive doublings.
  bool half = false;
  /// True while the destination retains a source, even after its last entry moves.
  bool migrating = false;
  /// Packed suffix bytes per front slot, excluding the fingerprint.
  unsigned key_bytes = 0;
  /// Packed value bytes per front slot. Zero for sets.
  unsigned value_bytes = 0;
  /// Total requested bytes, excluding sessions, callables, transient stack
  /// space and allocator overhead. Physical residency can differ.
  std::size_t bytes() const noexcept {
    return storage_bytes + worker_bytes + transport_bytes + retiring_transport_bytes;
  }
};

/// Operation tags for handle::bind. A binding accepts both individual
/// requests and spans. Use the named constants at call sites.
namespace op {
/// Tag type of get.
struct get_t {};
/// Read membership and, for maps, the value.
inline constexpr get_t get{};

/// Tag type of set.
struct set_t {};
/// Insert a set member or assign a map value.
inline constexpr set_t set{};

/// Tag type of modify.
struct modify_t {};
/// Decide new membership or value from the current state on the owner.
inline constexpr modify_t modify{};

/// Tag type of combine.
struct combine_t {};
/// Modify a map with a separate operand per key.
inline constexpr combine_t combine{};

/// Tag type of erase.
struct erase_t {};
/// Remove the key if present.
inline constexpr erase_t erase{};

/// Tag type of scan.
struct scan_t {};
/// Visit all live entries, using one submission index for the traversal.
inline constexpr scan_t scan{};
}  // namespace op

/// Optional decision returned by a map modifier or combiner.
enum class modify_action {
  keep,  ///< Store the resulting value, inserting if absent.
  erase  ///< Remove the key, leaving an absent key absent.
};
}  // namespace ikea::ht
