# A single-worker comparison from checkout

Use this before changing any implementation. It measures reserving or
priming a dictionary, submitting a complete operation stream, delivering
its indexed answers and settling the work. Look at each stage. The
headline time covers submission through settlement. Setup and the
full answer and content checks are separate.

## A reproducible first draw

The [survey quick start](Survey.md#compare-implementations) lists the
build prerequisites. Start with one worker, four tasks and an ordered
range of population sizes. The first draw explores that range with
paired individual and span submissions. The replay keeps four of five
walks and replaces one. The final draw preserves settings and changes
seeds to challenge the finding.

```sh
make -j4 build/benchmark/slice test-survey
python3 tools/survey.py stream job=slice task=read,assign,increment,mixed \
  entries=30017,71129,104731,135277,182309,236971,319187,463019 \
  requests=343019 domain=wide,dense value_bytes=2,8 hit=5,91,100 \
  probes=256 window=1,2039 --cross window --follow entries --points 5 \
  --focus ikeaht --walks 5 --balance --seed 47033 --samples 4
python3 tools/survey.py stream-again --replay stream \
  --fresh .2 --seed 705018 --samples 4
python3 tools/survey.py stream-check --replay stream-again \
  --confirm --seed 173317 --samples 4
python3 tools/decision.py stream-again --base boost --by task,window --check stream-check
python3 tools/survey.py stream-check --report | cmp - runs/stream-check/summary.csv
```

Read the coverage and seed counts before the averages. Five walks
cannot characterize every combination of task, packing and locality.
A new placement can test repeatability without covering a new regime.
Use `--plan` to see candidate settings and the saved manifest to see
what ran. `--fresh 0` is useful when checking exact reproduction.

## What the timer covers

IkeaHT uses one producer for the entire stream. Each operation goes
through a binding and an indexed visitor writes each requested answer
to its final position. A single completion covers the timed stream.
The first actual write to an empty reservation pays for field choice
and allocation. Compare `start=primed` and `start=reserved` separately.

* The [input](slice/input.cpp) constructs one known ordered stream
  and independent expected answers and final values. An assignment
  touches each key once. Hit percentage is the fraction already
  present. At `start=primed` all keys have been inserted and the
  fresh subset erased, so allocated pages and overflow can persist.
  At `start=reserved` only existing keys are loaded. Check faults,
  field widths, byte and capacity changes and remaining work before
  calling a timing resident.
* Reads draw keys with the stated membership. Increments operate on
  existing rows. Mixed streams repeat an update burst and up to three
  times as many reads, including the final short fragment. `hit` there
  refers to reads. Compare random, periodic, clustered or changing
  membership separately. The driver validates every output position,
  total population and all final values outside the timer.
* [Boost](slice/native.hpp) uses a reserved flat map with `find` for
  lookups and existing counters, and `insert_or_assign` for an upsert.
  The two participants pay for preparing their calls, updating the
  dictionary and making all results available. Neither pays for thread
  creation. The single-worker run cannot predict transport or scaling.
* `window=1` means queued individual submission. Larger windows
  bound a span. Neither defines an owner execution width. `probes`
  is a setting only for participants that support it. Compare
  active widths within a participant. A width-independent participant
  is a drift control. The timer includes setup of operation bindings
  in this fixture.

## Run the driver directly

Use CMake to build an executable without the Python survey. For example,
in a Visual Studio developer shell with the C++ workload installed, run
the following commands in PowerShell. Use a fresh build directory.

```powershell
cmake -S . -B build/win -A x64 -DBUILD_TESTING=OFF -DIKEA_HT_BUILD_SLICE=ON -DBOOST_INCLUDE_DIR=C:/deps/boost_1_90_0
cmake --build build/win --config Release --target slice
./build/win/Release/slice.exe task=read hit=50 entries=209759 requests=271019 window=2039 reps=4
```

The driver prints CSV. Rotation zero is the first pass. On Windows and
macOS it uses one unpinned thread without PMU counters. On Windows,
faults and preemptions are unavailable and a short interval can return
zero thread CPU time. Increase the work per rotation and inspect the
wall clock separately. On macOS, the Python survey also supports this
driver with `job=slice` and no explicit pinning.

## Comparing Abseil and F14

`make peers` adds an optional executable. It uses the same streams,
expected answers, timer and allocation counters as the two-map comparison.
Use a release build of Folly with F14 enabled and a recent Abseil.
Set `PEER_FLAGS` and `PEER_LIBS` if the compiler cannot see Folly and
`pkg-config absl_flat_hash_map`. The tested versions are Folly
`v2026.11.30.00` and Abseil `20260107`.

```sh
make -j4 peers BOOST=/path/to/boost_1_90_0
python3 tools/survey.py maps job=slice task=read,increment,assign,mixed \
  entries=90013,710851,1500791 requests=491737 hit=5,95 window=2048 \
  --balance --walks 5 --cross task --samples 5 --seed 473711 \
  --arms ikeaht,boost,abseil,f14,abseil_prefetch,f14_prefetch
python3 tools/decision.py maps --base boost --by task
```

`abseil` uses `flat_hash_map` and `f14` uses `F14FastMap`. Both use their
default key hashing and equality. [The other two callers](slice/peers.cpp)
issue native hints in blocks of up to 32 without looking past the end of
the current operation or window. Abseil uses `prefetch(key)`. F14 uses
`prehash` and `prefetch` and passes the tokens to `find` or
`insert_or_assign`. The clock includes all that work. With a one-key
window they use ordinary calls. Requested memory covers live allocator
blocks. The F14 tokens are temporary stack storage. Hash state internal
to a participant can change between processes even on an exact replay.

These are single-worker maps. Their presence here implies no ability
to update a shared map from several threads. `make test-benchmark`
checks these callers too when the optional driver has been built.

## Adding a participant

Implement one whole-phase caller following [subject.cpp](slice/subject.cpp).
Keep submission through delivery inside `apply`. Report remaining
storage work through `settle`, capacities and allocation through `state`
and the final values through `readback`. The entry point calls
`Trial::measure<Caller>()` once. Register a name and a function pointer
in the [driver](slice/main.cpp) with the participants that actually
link. Only the whole trial uses indirection. Each caller's row loop
can inline through the public interface.
