# API and execution reference

Include `<ikea/ht.hpp>` and use `namespace ht = ikea::ht;`. An
`ht::table<K, V>` is a map and `ht::table<K>` is a set. See
[the tutorial](Using.md) for a complete parallel build and probe.

[Types](#choosing-a-representation) · [Settings](#configuration) · [Operations](#operations) ·
[Errors](#closing-and-errors) · [Scan](#scanning-the-table) ·
[Service](#ownership-and-service) · [Routing](#placing-work-upstream) ·
[Team changes](#maintenance-and-transitions) · [Memory](#budgeting-memory)

## One sequence of requests

A handle gives one producer a sequence of indices. Each binding is a
copyable object you call to submit work. Here `index` is a
`ht::table<std::uint32_t, std::uint64_t>` with one worker. Set up the
outputs and bindings before submitting the first key.

```cpp
std::array<std::uint64_t, 3> values{};
auto h = index.prepare();
auto get = h.bind(ht::op::get, [&](auto r) {
  values[r.index] = r.found ? r.value : 0;
});
get(7);
const std::uint32_t more[] = {8, 7};
get(more);
h.close();
while (index.pending())
  index.progress();
if (!h.outcome())
  throw std::runtime_error("lookup failed");
```

Indices 0 and 2 both refer to key 7. Use the index for placement,
regardless of the order in which the answers arrive. A result can
arrive during submission, including the call that assigned its index.
Prepare outputs **before** calling the binding. Use `r.found` separately
if absence must differ from zero. A span and a series of individual
calls can feed the same wave of work.
Call `get(event.key)` as you filter events. There is no need to gather
a separate column before calling the library.

* Indices start at zero and count requests across **all** bindings on
  a handle, including silent edits. Each accepted submission returns its
  first index. An empty span returns the next index without consuming it.
* Supply individual keys or `ht::span<const K>`. Map assignment and
  combination take a value or a second, equal-length `ht::span<const V>`.
  Borrowed inputs must remain alive and unchanged through the call,
  even during callbacks. They can be reused as soon as the call returns.
* Operations on the **same key and handle** execute in submission order.
  Different handles can interleave. Result callbacks can arrive in any
  order. Repeated reads may share a lookup while retaining all indices
  and deliveries. Every executed edit uses the actual state at commit.
* `close()` stops admission, publishes partial boxes and returns without
  waiting or invoking user code. A local tail can run on a later turn.
  Spans carry no implicit completion boundary. To depend on a finished
  phase, close, drive completion and start another handle.

In C++20 and later, `ht::span` names `std::span`. In C++17 it is a
read-only view of a contiguous column. Pass an array or vector directly,
or construct `ht::span<const K>(data, count)`. A default-constructed view
is empty. It supports `data()`, `size()`, `empty()`, indexing, iteration,
`first(n)`, `last(n)`, `subspan(offset)` and `subspan(offset, count)`.
Keep indices and slices in bounds. For example, `get(keys.subspan(2, 4))`
submits four keys starting at index 2 of the input view.

## Choosing a representation

Start with unsigned integers. Choose an unqualified, trivially copyable
type of at most eight bytes for each key or value. It must support copy
and move construction. Use types for which
`std::has_unique_object_representations_v<T>` is true.
Scalar floating-point types of that size are also accepted, so +0
and −0 can be different keys. Represent other layouts explicitly,
for example as an array of bytes. All-zero bits must represent a
valid map value. Keys compare by **bit pattern**, even for types with
a different `operator==`. IkeaHT stores no references to input objects.
[Older C++17 compilers](Integration.md#choosing-the-language-standard)
without a bit-cast intrinsic also require trivial default construction.

## Configuration

The table stays at one address. Pass an [`ht::config`](../include/ikea/ht/types.hpp)
at construction, before starting the workers. Defaults give one mutable
worker. In C++17, assign the desired fields on an `ht::config` object.
C++20 designated initializers follow the order below.

| Field | Default | Meaning |
|---|---:|---|
| `initial_capacity` | 0 | Estimated live keys. Reserve for distinct keys, even when each appears many times. Storage starts on the first edit. |
| `seed` | 0 | Zero requests a fresh public placement seed. A fixed seed leaves overflow placement and delivery order unspecified. |
| `probe_width` | 256 | Requests per execution wave, 1–256. Independent of the input span length. |
| `workers` | 1 | Mutable owners. Each needs a driver and at least one region. A single worker needs no transport. |
| `box_capacity` | 128 | Requests per transport box, 1–256. A full box can take several waves. |
| `credits` | 4 | Boxes per producer and owner pair, at least two. More can reduce waits at the cost of space. |
| `transport_budget` | 256 MiB | Limit on requested transport bytes per mutable team, including reconstruction. |

The **submission window** in a benchmark is how many rows the caller
hands over at once. It is not a table setting. A box can fill across
several calls, and its owner processes at most `probe_width` requests
in one wave. [Transport space](#budgeting-memory) grows with the square
of the mutable worker count. Frozen readers and a single owner need no
boxes. The constructor checks the box size and credits even for one
worker.

Reservations allow growth and repacking. They do not pre-touch every
page, so early edits can incur page faults. A fall in population or value
range does not automatically shrink the table or narrow its fields.

## Operations

In this table `visit` receives `ht::result<K, V>` by value on the
producer. It contains `index`, `key`, `found` and, for maps, `value`.
A miss supplies zero value bits. On edits the optional visitor sees
the **prior** state, including absence. Omit the visitor for silent edits.

| Bind on `h` | Submit | Effect |
| --- | --- | --- |
| `bind(ht::op::get, visit)` | keys | Read membership and any value. |
| `bind(ht::op::set[, visit])` | keys and map values | Insert set members or assign map values. |
| `bind(ht::op::erase[, visit])` | keys | Remove if present. |
| `bind(ht::op::modify, edit[, visit])` | keys | Compute membership or a map value at the owner. |
| `bind(ht::op::combine, edit[, visit])` | keys and map operands | Pass an extra operand to the map modifier. |
| `bind(ht::op::scan, visit)` | `()` or `(ht::scan_scope::partition)` | Visit all entries or this worker's share, with one index per traversal. |

Map modifiers take `(K key, bool found, V& value)`. Use `V&` or `auto&`
so changes reach the stored value. A callable accepting a temporary
in that position, including a by-value or forwarding parameter, is
rejected. On a miss `value` starts at zero bits. A combiner takes the
operand last, by value.
Return `void` or `ht::modify_action::keep` to store the result, or
`ht::modify_action::erase` to remove the entry. Set modifiers take
`(K key, bool found)` and return the desired membership as a `bool`.

For example, aggregate order amounts by customer. Here `customer` and
`amount` are equal-length columns of the map's key and value types.
The same customer can appear many times.

```cpp
auto sum = h.bind(ht::op::combine,
                  [](auto, bool, auto& total, auto amount) noexcept {
                    total += amount;
                  });
sum(customer, amount);
```

An edit must be const-callable and `noexcept`. Different owners can
invoke the same object concurrently. Do not retain a reference to its
working value or depend on external side effects. An edit can run
before an allocation fails. Result and completion callbacks run on
the producer, potentially on a different thread from the edit.

## Closing and errors

A handle is move-only. Moving transfers the right to close it and
collect its outcome. Binding copies continue to share the operation.
If a visitor can close the handle, check `get.closed()` before submitting
more work. An accepted span finishes admission even if a callback closes
the handle partway through the call.

**During setup**, `prepare` and `bind` may throw while allocating or
constructing a callable. IkeaHT copies lvalues and moves rvalues.
An invalid worker passed to `prepare` throws `std::out_of_range`.
Binding on a closed or moved-from handle or binding an edit on a
frozen table throws `std::logic_error`.

An open handle counts toward `pending()`, even during setup. Destroying
or overwriting an open handle with no accepted requests discards its
callables immediately. No notification runs and no progress is owed.
Empty spans and rejected calls accept no requests. An explicit
`close()` always requests completion, even for an empty sequence.

**From the first accepted request or explicit close**, keep referenced
objects alive through completion. Destruction closes without waiting.
Close is idempotent. Submission, `close()`, `pending()`, `progress()`,
`done()` and `outcome()` are each `noexcept`. This is why the lookup
example needs only one service loop. To check a call in your own
driver, write `static_assert(noexcept(get(more)));`.

Preparing arguments, binding more operations or doing other work
between calls can still throw. In that case catch failures while the
outputs are alive, stop submitting, close and drive progress before
unwinding. On a team, keep serving peers too.

**At completion**, `progress` destroys the operations. If you supplied
a `noexcept` finish callback to `prepare`, the producer calls it once
with the final `ht::completion`. On return, `h.done()` becomes true.
Once done, call `h.outcome()` on the producer to get a copy. Check
the outcome even when `pending()` is zero.

### Reading a failed outcome

For a completion `c`, `bool(c)` is false if a submission was rejected,
`processed != submitted`, execution or a visitor threw, or a scan was
interrupted. More than one can happen on a handle.

* Unequal column lengths or a call that would take the handle past
  `UINT64_MAX` requests reject the **whole call**. It returns
  `ht::no_index` and consumes no indices. `submission_error` keeps the
  first reason, `ht::rejection::unequal_columns` or
  `ht::rejection::index_limit`. You can still submit calls that fit.
  Indices use `ht::index_type`, a 64-bit unsigned integer even on
  32-bit targets. At exhaustion an empty span also returns the next
  index, `ht::no_index`, without reporting an error.
* `submitted` counts admitted requests. `processed` counts successful
  executions, including misses, silent edits and each completed scan.
  A request that cannot allocate fails alone. It leaves its key as it
  was and has no result. Requests on either side of it can still
  succeed. `execution_error` holds the first observed error. There is no
  rollback or global retry offset.
* `delivered` counts result invocations, including scan rows, up to
  `UINT64_MAX`. A throwing visitor sets `callback_error` on the first
  throw. Delivery continues. You can use `std::rethrow_exception` with
  either nonempty exception pointer after the driver has finished.
* `scan_interrupted` reports an interrupted scan. Discard its partial
  results if you need an exact traversal.

`scan_stopped` separately reports that a visitor ended at least one
scan early. This alone is a success. Both scan flags describe the
whole handle. Both can be true even for the same scan.

### Driver preconditions

IkeaHT prints a diagnostic and calls `std::terminate` for submission
through a closed binding, `outcome()` before `done()`, an invalid
worker passed to `progress`, reentry into an active worker or table
destruction with outstanding sessions. This applies in release builds
too. Stop and join the drivers before destroying the table. The
application is responsible for exclusive access to each driver and the
lifetime of objects captured by reference.

## Scanning the table

To enumerate a stable map, bind a visitor and submit one traversal.
This example uses one worker. Accumulate into a temporary so an
interrupted traversal or a failed visitor cannot publish a partial sum.

```cpp
std::uint64_t total = 0;
auto h = index.prepare();
auto scan = h.bind(ht::op::scan, [&](auto row) { total += row.value; });
scan();
h.close();
while (index.pending())
  index.progress();
if (!h.outcome())
  throw std::runtime_error("incomplete scan");
return total;
```

A scan on stable storage visits each entry once in unspecified order.
The order can reveal physical grouping, including which records occupy
the back yard. Do not rely on it for sorting, sampling or concealment.
The cursor advances in fragments, even during growth. A subsequent
request from that handle respects the scan on its owner. On a mutable
team there is no cross-owner snapshot. Another handle can edit between
fragments, or an owner can observe a new generation. An interruption
can leave delivered rows from only part of the table. Check completion
and discard partial results before retrying. For a stable traversal,
exclude writers and settle first, or freeze the table.

To find any key with a particular value, return `ht::scan_action::stop`
on a match and `ht::scan_action::next` otherwise. This ends callbacks
for that scan immediately, even if replies from other owners are in
flight. Keep driving the handle. Each open cursor must still be released.
Other requests, including subsequent scans, are unaffected. A visitor
exception is recorded and delivery continues. A cursor invalidation
reported by another owner still counts as a failure.

For parallel output, submit `scan(ht::scan_scope::partition)` once per
worker. Finish all edits on **every** producer first. One completed
handle can leave other producers' writes in transit to its own worker.
End the write phase and drive the whole team until the table has no
pending sessions. Keep the table stable through the last scan. On a
mutable team each worker visits the keys it owns. On a frozen team each
reader visits a disjoint range of regions. Some ranges can be empty,
particularly when readers outnumber regions. Use a separate output per
worker. The union covers every entry once when all scans succeed and run
to the end. A stop affects just that worker's scan. The default `scan()`
still delivers the entire table on its submitting worker.

Each local worker has room for one traversal. Starting another scan on
that worker, or submitting more keys on the scanning handle, can finish
the earlier traversal inside the call. To yield between fragments, submit
the scan last, close the handle and call `progress` in your service loop.
A team also preserves the scan's position at each owner. A second scan
on the same handle waits for the earlier traversal to finish.

## Ownership and service

A mutable team divides the key space between owners. Each worker
both submits requests as a **producer** and executes work as an
**owner**, including work submitted elsewhere. Give each worker
one exclusive driver, including its handles, bindings and callbacks.
Synchronize externally to transfer that role. A worker can host many
handles. Calling a binding may execute earlier work and invoke visitors
for other handles on that worker. A result or completion callback may
close a handle on its own producer. An input span already admitted
finishes submitting. Do not drive the worker recursively or use a
producer's handle from an owner edit running on another thread.

Use `prepare(worker)` or `prepare(worker, finish)` on a team. Every
producer can submit every key. Its owner executes the edits. Each
producer shares a bounded number of boxes with each owner. If credits
run out, **submission can wait for a peer** while serving other work.
Keep handlers short and avoid waiting for another driver inside a
callback.

The [parallel example](../examples/parallel.cpp) starts one driver per
worker. A driver that has finished submitting continues calling
`progress(i)`. A blocking barrier before this loop could strand another
producer waiting for space. The team can stop once all producers have
finished submitting and `pending()` is zero. Zero alone cannot exclude
a producer that has yet to start. A false return from `progress` can
mean that the peer has yet to reply.

One local progress call can issue a queued tail and visit a fragment
of a scan from a different handle. On a shared team it can execute one
incoming wave and deliver a reply or expand one group of repeated
lookups. Both paths can complete at most one closed handle per call.
An open handle can retain work between calls. Always close to release
its final requests.

### Running inside an executor

The [driver](../examples/drivers.hpp) uses a launch gate and a countdown.
No one touches the table until all threads exist. Each producer closes
its handle and signals the countdown, including on an exception. Then
each driver runs the same loop. Here `remaining` is a `std::atomic<unsigned>`
initialized to the number of producers and `i` is this worker's index.

```cpp
--remaining;
while (remaining.load() || table.pending())
  if (!table.progress(i))
    std::this_thread::yield();
```

* Reserve a runnable slot for each owner **before** any producer starts.
  An OS can time-slice runnable threads. A pool with queued owners can
  deadlock when all its running tasks wait for those owners. Yielding
  inside a running task cannot free a pool slot by itself.
* On early exit, ask producers to stop admitting work. They must still
  close, deliver accepted results and serve peers. Store outputs outside
  the submitting function if it can unwind before delivery. The driver
  joins everyone before rethrowing. There is no cancellation of accepted
  edits or takeover of an abandoned owner.
* Do expensive work outside callbacks. Pass results to a downstream
  operator through storage that can accept them without blocking. If the
  same pool drives two mutable tables, split work into phases or reserve
  independent capacity. A worker waiting for space on one table cannot
  serve the other. Avoid circular waits across tables.
* Once a table is frozen, a driver can stop when its own handles finish.
  Waiting for everyone else's `pending()` can delay it unnecessarily.

### Placing work upstream

If a query plan already distributes rows by key, it can send each
row to the driver that owns the corresponding part of the index.

```cpp
auto route = index.routing();
for (const auto& row : rows)
  exchange.send(route(row.key), row);
```

Here `exchange` belongs to the application. Each destination still
uses the same `prepare` and `bind` calls. Any producer can submit a key,
including one placed elsewhere to balance hot rows. A separate scatter
just to use the table can cost more than it saves. One large exchange
can also require much more space than the table's bounded transport.

The copyable rule takes constant space and reads no table memory.
Its result lies in `[0, route.workers())`. You can take a copy during
ordinary submissions and reuse it across growth. Synchronize before
changing the team. Take a new copy after a resize. A stale copy still
computes the old worker numbers, some of which may no longer exist.
Submitting on any valid worker uses the current assignment. After
freeze, discard the rule. Calling `routing()` then throws
`std::logic_error`.

Two rules for the same key type compare equal when their permutation,
worker count and assignment period agree. Equal rules can co-partition
the same keys even for different value types. Use the same nonzero
seed, worker count and reservation for two fresh tables. Equal seeds
alone are insufficient. Compare the rules again after changing teams.
Worker numbers identify logical destinations. The application chooses
which threads and cores drive them.

Check the number of events per destination on a sample of your data.
Very popular keys can concentrate the work on a few owners. With a
non-power-of-two worker count, even uniform traffic can be uneven
because the [assignment period](Architecture.md#regions-and-ownership)
stays fixed through growth. A realistic initial capacity can give the
team more ranges to distribute. Check the memory cost before increasing
a reservation.

### Placing data and threads

IkeaHT creates no threads and sets no affinity or memory policy. On a
first-touch system, place each driver on its intended core **before**
building. Keep it there through growth. Its writes usually establish
the placement of that owner's ctrl and slots pages. The allocator,
page size, memory policy and operating system can all affect residency.
The thread creating the team initializes shared metadata. Different
threads can first touch the request data and the replies in a lane.
Check actual placement when it matters.

Changing the worker count reassigns ranges without moving their
existing pages. Calling `freeze` leaves the data in place too. A
frozen reader can reach any page directly and needs no partner to
serve requests. If inputs are uniform, a reader on one of two equally
populated nodes can still access about half the table remotely.
Consider placing the work upstream if the application already has a
partitioning step. Do not rely on an owner number to identify a
physical node.

## Maintenance and transitions

| Boundary | What it establishes |
|---|---|
| `h.close()` | The producer has stopped submitting on this handle. Delivery can still be outstanding. |
| `h.done()` | This handle has finished. Check `h.outcome()` for success. Other producers can still send edits to this owner. |
| All producers have finished submitting and `index.pending() == 0` | All sessions have completed. Synchronize the drivers before inspecting the table or changing teams. |
| `index.settled()` | No storage maintenance or transport retirement remains. Check at a synchronized boundary. |

Inspect `size()`, `stats()`, `settled()` and `max_shards()` at an
externally synchronized boundary. Storage work can remain after every
handle completes. Ordinary service helps it. To finish explicitly,
after joining the workers, use the following loop.

```cpp
while (!index.settled())
  for (unsigned i = 0; i < index.workers(); ++i)
    index.maintain(i);
```

An automatic maintenance failure pauses assistance on the affected
owner. `stats().stalled_workers` counts these workers. An explicit
`maintain` retries and propagates any failure. Already committed
requests remain committed. A live cursor can temporarily prevent
maintenance. Finish pending sessions first. Storage settlement is
optional before destruction.

At a synchronized boundary with no live sessions, `resize_shards(n)`
can change the number of owners, including during migration. It keeps
the same storage pages. The new team must fit the transport budget and
the available region families. `freeze(readers)` requires settlement
and replaces mutable owners with independent direct
readers. One reader is the default. Drive each reader until **its own**
completion. Repeating freeze succeeds with the same reader count.

After every reader has finished and the drivers have synchronized,
`unfreeze(writers)` restores mutable access in place. Choose up to
`max_shards()` owners and recapture the routing rule. The default is
one owner. A closed handle can still have outstanding deliveries.

Team changes report conflicts by returning false. An invalid count,
excess transport request or allocation failure can throw without
changing the team. Worker zero retires detached transport a row at
a time through `progress` or `maintain`. It must finish before the
next team change. During retirement both teams can consume memory.

## Budgeting memory

A mutable team has one lane per producer and owner pair, including
the producer's own lane. At default settings, each lane has four
boxes of 128 rows. Each box reserves 25 bytes per row for
the code, value, position and presence flag, plus box and lane metadata.
A single mutable worker and a team of frozen readers need no lanes.

Use `stats()` **between** phases. For example, on Linux x86-64 with
Clang 21, before inserting anything, the default configuration gave
these requested sizes.

| Workers | Worker and table objects | Transport |
| ---: | ---: | ---: |
| 1 | 4.8 KiB | 0 |
| 8 | 36.3 KiB | 0.82 MiB |
| 32 | 144.3 KiB | 13.08 MiB |
| 64 | 288.3 KiB | 52.32 MiB |

`stats().bytes()` includes storage, worker state, current transport
(including any reconstruction space) and retiring transport. The
default 256 MiB budget applies to one team's transport. Plan separately
for the table, both teams during a change, handles and operations,
worker stacks, allocation overhead and any input and output buffers.
For example, storing one 64-bit answer per request in the first
example costs another eight bytes per request. A streaming sum may
need just one counter per producer instead.

Measure [resident memory and service delays](Performance.md#growing)
with the allocator and thread pool you deploy. Lazy allocation, page
faults and reclamation make requested bytes and peak physical memory
different quantities. There is no hard latency bound.
