# Building and integrating IkeaHT

IkeaHT 0.2.0-rc.3 is a header-only C++20 library. The smallest
distribution contains the include tree, [LICENSE](../LICENSE) and
[NOTICE](../NOTICE). The full distribution adds the [examples](Using.md),
[tests](../tests/README.md) and [performance survey](../bench/README.md).
The library itself needs a little-endian target, a C++ runtime with
exceptions and any threads the application uses. It has no Boost
dependency.

## Vendoring the library

Copy `include/ikea/` intact and keep the two notices with it.
The include path should point to the directory **containing** `ikea/`.
With that path set, a program includes `<ikea/ht.hpp>` and can use
`namespace ht = ikea::ht;`. For example, from the source directory on
Linux or macOS, compile the [two-worker example](../examples/parallel.cpp).

```sh
mkdir -p build
c++ -std=c++20 -O3 -pthread -Iinclude examples/parallel.cpp -o build/parallel
./build/parallel
```

With CMake 3.21 or later the source tree supplies an interface target.
For an executable called `query` that uses threads, the relevant part
of its build is

```cmake
find_package(Threads REQUIRED)
add_subdirectory(vendor/ikeaht)
target_link_libraries(query PRIVATE ikea::ht Threads::Threads)
```

The target adds the include path and C++20 requirement. It links the
system `bcrypt` library on MinGW (add `-lbcrypt` when compiling directly).
An embedded build adds no tests, examples or benchmarks. Building the
source project on its own enables the [tests](#testing-a-build) by default.

## Choosing the target

Use **one version and one set of target options** for every translation
unit that includes IkeaHT in a program. The compiler selects instructions
at build time. For a heterogeneous fleet, select the baseline supported
by every target CPU. For a single deployment, the compiler's native
target can exploit a wider vector unit.

| Build | Where the options come from |
|---|---|
| CMake | The application or toolchain file sets the target. `ikea::ht` adds no architecture flags. |
| GNU Make | `TARGET` defaults to `-march=native` for local checks. Change `BUILD` when changing compiler, target, flags or benchmark dependencies. |
| Several ISA variants in one application | Confine the table and operations on it to one consistently compiled component. Pass ordinary key and value columns across that boundary. |

Target macros change inline definitions. Letting the linker choose
between inconsistent definitions violates the one-definition rule.
Link order cannot make that safe. The package has no runtime dispatcher.
Inlining, LTO, link order and the actual call sites all affect where hot
instructions end up.

`ht::version` identifies the source release. The public declarations
are in `<ikea/ht.hpp>` and `<ikea/ht/types.hpp>`. Names under `detail`
are implementation details. Interfaces may change before a stable
release. Recompile all consumers together on upgrade. There is no
stable ABI, persistence format or guarantee of identical routing across
releases. Save original keys and values for rebuilding an index.

## Testing a build

The contract tests, consumer link checks and executable examples run
offline. From the project root, run the following with CMake 3.21 or
later. The commands work with both single- and multi-configuration
generators.

```sh
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/cmake --config Release --parallel 4
ctest --test-dir build/cmake -C Release --output-on-failure
```

With GNU Make, `make -j4 test examples` uses the local target. This
example tests a baseline x86-64 build on Linux.

```sh
make -j4 CXX=g++ TARGET=-march=x86-64 BUILD=build/baseline test examples
make CXX=g++ test-diagnostics
```

The second command also needs Python. It compiles small client mistakes
and checks the resulting messages. The [test guide](../tests/README.md)
connects each guarantee to its executable and gives sanitizer commands.
The two consumer executables pass an active session across translation
units and reverse the link order.

To inspect throughput with the same compiler, build the benchmark in a
matching directory. This uses Boost 1.90.0 headers and Python 3.11+.

```sh
make -j4 CXX=g++ TARGET=-march=x86-64 BUILD=build/baseline \
  BOOST=/path/to/boost_1_90_0 operators
python3 tools/evaluate.py quick --binary build/baseline/benchmark
```

[One short comparison](../bench/README.md#one-short-comparison) can
fetch the pinned headers. [Reproduction recipes](../bench/Reproduce.md)
run the measured workloads. The [single-worker driver](../bench/Slice.md#run-the-driver-directly)
also builds standalone through CMake on Windows.

## What does a linked client cost?

On Linux, build and run the [example consumer](../bench/client.cpp)
in four configurations. The [audit](../tools/footprint.py) needs
Python 3.11 or later, a C++20 compiler, GNU `nm` and `size`, `tokei`
and `clang-format-21`. From the source root, run

```sh
mkdir -p build
python3 tools/footprint.py --cxx c++ --output build/footprint.json
```

By default the compiler uses `-O3 -march=native`. To test a different
target use, for example, `--flags=-march=x86-64-v3` on a machine that
can run it. To compare two releases, keep the compiler and client
fixed and pass `--include` the other release's IkeaHT include directory.

The local client exercises a map and a set. The team build adds owner
changes, traversal and freezing. Compare their total `.text` with the
bytes attributed to symbols that name `ikea::ht`. Inlining can move
code outside those symbols. The two remaining builds each add five
clients, varying either the types or the callbacks. Their marginal
cost is the change in total `.text` from the team build divided by five.
The JSON records compiler flags, hashes and the largest symbols.
These numbers describe a particular link. Profile the application
itself to see where its hot instructions land.

For scale, the native x86-64 build on a Ryzen 9700X gave these sizes
in bytes. The last two columns are marginal `.text` costs per additional
client, rounded to the nearest byte. With `--phases` each team client
binds two more visitors, scans partitions, ends a search early and
resumes updates after freezing.

| Compiler | Local, attributed | Team, attributed | Team, total | Type change | Callback change |
|---|---:|---:|---:|---:|---:|
| Clang 21 | 69,878 | 78,239 | 85,158 | 13,833 | 12,496 |
| GCC 15 | 93,299 | 94,905 | 107,711 | 12,020 | 9,347 |
| Clang 21 · `--phases` | 69,878 | 80,970 | 90,278 | 18,803 | 16,768 |
| GCC 15 · `--phases` | 93,299 | 99,234 | 110,687 | 16,384 | 15,392 |

Both compilers crossed the audit's **15 KiB** review level for
additional clients in the larger example. Each new lambda has its
own type, even if its body resembles another visitor. Reusing the
same operation in several places can matter as much as the choice
of key and value types.

## Checked configurations

The main targets are x86-64 and AArch64 Linux. The following checks
describe specific builds. Minimum compiler versions remain open.
The [performance guide](Performance.md#reading-the-measurements)
identifies the machines and flags used for timing.

| Target | Coverage |
|---|---|
| Linux x86-64 | GCC 13 and 15 and Clang 18 and 21 with libstdc++. Native tests and examples on a Ryzen 9700X at baseline, v2, v3 and native targets. Address, undefined behavior and thread sanitizers with Clang 21. |
| Linux AArch64 | Armv8-A executables from GCC 15 and Clang 21 under QEMU. Native operator comparisons and answer checks on Graviton4. |
| macOS Arm64 | Apple Clang 15 and Homebrew Clang 21 with libc++ on M1 Pro. Native benchmark checks with Zig C++ on M1 Pro and M4 Pro. |
| Windows x64 | MSVC 19.44, clang-cl 19.1 and Zig 0.15.2 MinGW clients on [Windows Server 2022](../.github/workflows/windows.yml). |
| Windows Arm64 | Cross-compiled objects and both consumer link orders with Zig. No runtime check. |
| WASI | Single-worker tests and both link orders under Wasmtime with WebAssembly exceptions, scalar and SIMD128. Browser and threaded WASM are unverified. |

For a port, start with the geometry, packed storage and migration tests.
Exercise both the baseline path and the target's widest available SIMD
path. Then run the stream, team and failure tests with the deployment
allocator. Check that the selected target and C++ runtime match the
application's own build before comparing throughput.

## Packaging and verification

`make dist` exports committed `HEAD` in a Git checkout. It checks the
file list and documentation links, and writes two unsigned tarballs
and their SHA-256 files to `build/dist/`. The `-headers` package
matches the corresponding files in the full source distribution.
To check the source archive, start beside the tarball and its digest.

```sh
sha256sum -c ikeaht-0.2.0-rc.3.tar.gz.sha256
tar xzf ikeaht-0.2.0-rc.3.tar.gz
cd ikeaht-0.2.0-rc.3
make -j4 test examples
```

The digest lets a build check the exact bytes it received. Pin it
alongside the chosen version in the application's dependency records.

## Operating limits

* **Service belongs to the caller.** On a mutable team every worker
  must keep running until the producers stop and all sessions complete.
  A producer can wait for credit from a slow peer. A callback that waits
  for another worker can stall the team. Closing a handle never replaces
  driving completion. Destroying a table with unfinished sessions
  terminates the process.
* **Team size has a cost.** Each producer has bounded storage for each
  owner. With fixed box capacity and credits, transport space grows
  quadratically in worker count. Budget for scratch, input and output
  space, callbacks and allocator overhead too. A team change can retain
  the outgoing transport during retirement.
* **Storage is adaptive.** A reservation can still incur page faults.
  Growth and repacking can temporarily retain two generations.
  On systems with anonymous mappings the library can release migrated
  pages incrementally where the OS supports it. A table of one region
  and the allocation fallback can retain the whole source until
  retirement. No automatic shrinking
  or packing contraction follows a drop in population or value range.
  Even a short change in the input can have a lasting cost.
* **Work limits are local.** A single submission can serve multiple
  boxes and perform migration. Allocation, page faults, preemption,
  user code and waiting for peers all affect wall time. Individual
  submissions have taken milliseconds. There is no real-time guarantee.
* **Team changes require synchronization.** Reassigning shards changes
  logical ownership and leaves existing pages in place. Freeze is
  available on settled storage and permits independent reads. Returning
  to mutable access requires all readers to finish first.
  [Placement](Reference.md#placing-data-and-threads) remains with the application.
* **Placement is visible.** A caller can set the public seed and ask
  for the routing rule. Overflow placement uses a separate random word.
  A scan can reveal physical grouping. The design offers no secrecy,
  cryptographic or worst-case collision guarantee. Control input,
  resource budgets and admission in the surrounding application.
