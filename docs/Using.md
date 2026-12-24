# Counting events and sharing the index

Two reports need the number of events for each customer. Customer 7
appears in both halves of the input. We'll count every event once, then
let two readers use the same counts without coordinating their lookups.

All five examples build and run with `make -j4 examples`.
Start with [one worker](#one-worker) or go straight to
[the parallel program](#build-together-then-read-independently).
The [API reference](Reference.md) lists operations and lifetime rules.

## One worker

```cpp
#include <cstdint>
#include <ikea/ht.hpp>

namespace ht = ikea::ht;
using Id = std::uint32_t;
using Count = std::uint64_t;
```

An `ht::table<Id, Count>` maps an ID to a count. Prepare a handle for
one sequence of requests. Bind an operation once, then call it as many
times as needed.

```cpp
ht::table<Id, Count> counts;
Count answer = 0;
auto h = counts.prepare();
auto add = h.bind(ht::op::modify, [](Id, bool, Count& n) noexcept { ++n; });
auto get = h.bind(ht::op::get, [&](auto r) { answer = r.value; });

const Id events[] = {7, 9, 7};
add(events);
add(7);
get(7);
h.close();
while (counts.pending())
  counts.progress();
if (!h.outcome())
  return 1;
```

The first increment starts at zero. The lookup sees all three increments
for customer 7 because requests for **one key on one handle** execute
in order. The modifier receives a writable reference. It runs where
the record lives and must be `noexcept`.

Individual calls and spans can run together. An answer might arrive
during a submission or in `progress()`. Keep `answer` alive until
completion. **Close ends submission. Progress finishes the work. The
outcome says whether it succeeded.** Neither returning from a span call
nor closing the handle establishes success.

Prepare and bind can throw. The valid execution calls above are
`noexcept`. A failed operation or a throwing result visitor appears in
[the outcome](Reference.md#reading-a-failed-outcome).

## Build together, then read independently

Start a fresh program with the same type aliases.
[parallel.cpp](../examples/parallel.cpp) is the complete example.
IkeaHT creates no threads. A worker is a numbered context in the table.
A driver is the application thread currently responsible for it.

### 1. Set up on one thread

```cpp
constexpr unsigned workers = 2;
const Id events[] = {7, 9, 7, 23, 9, 7, 23, 7};
const auto ids = ht::span<const Id>(events);
ht::config options;
options.initial_capacity = ids.size();
options.workers = workers;
ht::table<Id, Count> counts(options);
```

The event count is an upper bound. An estimate of **distinct live IDs**
usually saves space if keys repeat often. Either way the table can grow.
The number of writers also sets a minimum size. For a small index
shared by many readers, [building with fewer writers](Performance.md#space)
can save memory. The reader count is a separate choice in step 4.

### 2. Give each driver a piece of the input

Both drivers can submit any key. Each also owns part of the table
and serves incoming requests for those keys. If two drivers submit
increments for customer 7, the same owner applies both.

```cpp
auto results = example::drive(counts, [&](unsigned i, auto& h, const auto&) {
  auto add = h.bind(ht::op::modify, [](Id, bool, Count& n) noexcept { ++n; });
  auto first = i * ids.size() / workers;
  auto last = (i + 1) * ids.size() / workers;
  add(ids.subspan(first, last - first));
});
for (const auto& result : results)
  if (!result)
    return 1;
```

[`example::drive`](../examples/drivers.hpp) is a small example of
application code. It starts the drivers together, prepares one handle
per worker and closes it when the function returns. It joins the
drivers and returns one completed outcome per worker.

### 3. Keep serving after the last submission

Inside `drive`, `remaining` is an atomic counter initialized to the number
of producers. Each driver decrements it after finishing its submissions,
even if its own input was empty.

```cpp
--remaining;
while (remaining.load() || table.pending())
  if (!table.progress(i))
    std::this_thread::yield();
```

A producer can fill all its boxes for a destination and wait **inside
submission** for that owner. Waiting at a barrier immediately after
close could strand it. Even a completed handle only describes its own
requests. Once the counter reaches zero, no producer can submit more work.
Once pending sessions reach zero too, delivery has finished. Both are necessary here.

![Suppose customer 7 belongs to region A, owned by worker 0. Both
halves of the input contain two events for that customer. Worker 0
closes first. Worker 1, which owns region B, sends its last updates
for A as it closes. Worker 0 keeps calling progress, applies the
two increments and sends a receipt back to worker 1. Both drivers
keep serving until all producers have closed and no sessions remain
pending. The application joins the drivers, checks outcomes, settles
the table and freezes it for two readers. Either reader can now
look up customer 7 directly and get the count of four.](figures/handoff.svg)

In an existing thread pool, reserve enough runnable slots for all
owners before starting. A parked owner behind a queue of producers can
prevent the entire team from finishing. See [running inside an
executor](Reference.md#running-inside-an-executor) for cancellation,
nested pipelines and shutdown.

### 4. Settle and freeze on one thread

After `drive` joins the workers and the caller checks their outcomes,
the counts are complete. There may still be buckets to move after a
growth step. One thread can now take a turn for each owner.

```cpp
while (!counts.settled())
  for (unsigned i = 0; i < workers; ++i)
    counts.maintain(i);
if (!counts.freeze(workers))
  return 1;
```

Freezing gives every reader direct access to every region. This
removes requests and replies between workers. A single worker already
runs locally. It can keep using a mutable table for a read phase.

### 5. Run the reports

Give each reader a different worker number. Here each handles one row of
`reports`. A result's index follows submission order even when delivery
order differs. Customer 99 has no events.

```cpp
const Id reports[workers][3] = {{23, 7, 99}, {9, 7, 23}};
std::array<Count, 3> answers[workers]{};
auto probe = [&](unsigned i) {
  auto h = counts.prepare(i);
  auto get = h.bind(ht::op::get, [&](auto r) { answers[i][r.index] = r.found ? r.value : 0; });
  get(reports[i]);
  h.close();
  while (!h.done())
    counts.progress(i);
  return h.outcome();
};
auto second = std::async(std::launch::async, probe, 1);
auto a = probe(0);
auto b = second.get();
if (!a || !b)
  return 1;
```

The reports contain `{2, 4, 0}` and `{2, 4, 2}`. Each reader can stop as
soon as **its own** handle is done. Both use the same index, with no
replication.

### 6. Accept another batch

When all readers are done and joined, retire any detached transport
left from the build. Worker zero handles this. Then choose a new writer
count. Here we resume with just one.

```cpp
while (!counts.settled())
  counts.maintain(0);
if (!counts.unfreeze())
  return 1;
```

With more than one writer, give every owner a driver again. If reads
and writes must interleave, stay mutable throughout. A phase change
needs synchronization, settlement and team setup. The data pages
remain in place.

## Choosing where requests run

Return to the two-writer build in step 1, before starting either driver.
For a flat input column, splitting by row keeps the code simple.
If an earlier operator **already exchanges rows by key**, it can send a
row straight to the right worker. The application supplies the exchange.

```cpp
auto route = counts.routing();
for (const auto& row : rows)
  exchange.send(route(row.customer), row);
```

* On a dual-socket host, pin the drivers before building so first touches
  can establish locality. Sending a row to the owner can save a second
  socket crossing. Creating an extra partitioning pass solely for the
  table adds reads, writes and temporary space.
* Across machines, partition by customer at the application level.
  Each machine has a separate table. Within a machine, its own
  `routing()` selects the local driver. For example, a receiving process
  can call `local_queue[route(row.customer)].push(row)`. IkeaHT supplies
  no network delivery or ordering across tables.
* Capture the [routing rule](Reference.md#placing-work-upstream) again
  after changing owners. It is stable through growth. A hot customer can
  still dominate one owner, even with perfectly placed input.

## Other ways to group work

### Discover a breadth-first frontier

[frontier.cpp](../examples/frontier.cpp) uses an `ht::table<Vertex>`
set of visited IDs. A set insertion can report whether the ID was
already present. Submit all neighbors of the current frontier. Two
vertices may lead to the same neighbor, but only its first insertion
adds it to the next layer.

```cpp
auto discover = h.bind(ht::op::set, [&](auto r) {
  if (!r.found)
    next.push_back(r.key);
});
for (auto v : frontier)
  neighbors(v, discover);
```

Close, finish and check the outcome before swapping layers. A wide
frontier provides independent work. A chain where each lookup produces
the only next key has little opportunity for overlap.

A graph with sparse vertex IDs can also use a frozen map from each ID
to its adjacency row, with a bitmap to track visits. The
[performance guide](Performance.md#following-links) shows how much a
wide frontier gains.

### Price unrelated requests

A server may have many requests in flight without a column of keys.
[requests.cpp](../examples/requests.cpp) submits only requests that
need a price. It records the output destination **before** calling
`get`, since a callback can run inside that call.

```cpp
if (request.needs_price) {
  waiting[count++] = &request;
  get(request.customer);
}
```

At the end of the scheduling turn, close even a short group. Keep
the requests alive through delivery. A handle per group works when
the group has one deadline. For independent lifetimes, one producer
can have several handles and attach a `noexcept` finish callback to
each [prepare call](Reference.md#closing-and-errors).

### Find any matching customer

A scan can end when the visitor finds enough information. On a
stable, single-worker table this finds any customer with four events.

```cpp
std::optional<Id> customer;
auto h = counts.prepare();
auto scan = h.bind(ht::op::scan, [&](auto r) {
  if (r.value != 4)
    return ht::scan_action::next;
  customer = r.key;
  return ht::scan_action::stop;
});
scan();
h.close();
while (counts.pending())
  counts.progress();
if (!h.outcome())
  return 1;
```

Order is unspecified. The stop ends callbacks for this scan. Outstanding
fragments can still need service.

### Count repeat customers in parallel

Suppose the report needs just the number of customers with two or more
events. After **all** writers have completed and the index is frozen
in step 4, each reader can scan its own share. Use this in place of
the two reports in step 5.

```cpp
std::size_t repeats[workers]{};
auto scans = example::drive(counts, [&](unsigned i, auto& h, const auto&) {
  auto visit = h.bind(ht::op::scan, [&, i](auto r) { repeats[i] += r.value >= 2; });
  visit(ht::scan_scope::partition);
});
for (const auto& scan : scans)
  if (!scan || scan.scan_stopped)
    return 1;
std::size_t customers = 0;
for (auto n : repeats)
  customers += n;
```

The answer is three. Each callback keeps its worker number by value
because it can run after the submitting function returns. A stop affects
only that worker's scan.

One subtotal per worker is cheap to combine. If the next operation needs
every row in one vector, building separate vectors and copying them into
a final column can cost more time and space than one whole scan. A
[partition scan](Reference.md#scanning-the-table) is especially useful
when the next operation can keep working on the pieces.

### Recover from a broken input

[recovery.cpp](../examples/recovery.cpp) simulates an input failure
after two increments. The drivers stop taking new work, close, serve
their peers and join before reporting the failure. Already committed
increments survive. The example discards that partial index and builds
a fresh one from restored input. Replaying into the partial table could
count some events twice.
