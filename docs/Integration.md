# Building and integrating IkeaHT

IkeaHT is a header-only library for C++17 and later. The smallest
distribution contains the include tree, [LICENSE](../LICENSE) and
[NOTICE](../NOTICE). The full distribution adds the [examples](Using.md),
[tests](../tests/README.md) and [benchmarks](../bench/README.md).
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
c++ -std=c++17 -O3 -pthread -Iinclude examples/parallel.cpp -o build/parallel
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

The target adds the include path and requires at least C++17. If your
project relied on IkeaHT to select C++20, set
`target_compile_features(query PRIVATE cxx_std_20)` explicitly.
The target also links the system `bcrypt` library on MinGW (add `-lbcrypt`
when compiling directly).
An embedded build adds no tests, examples or benchmarks. Building the
source project on its own enables the [tests](#testing-a-build) by default.

## Choosing the language standard

Arrays and vectors work directly in both modes. To submit part of a column,
use [`ht::span<const T>`](Reference.md#one-sequence-of-requests).
In C++20 and later this is `std::span<const T>`. Existing C++20 callers can
keep using standard spans, constrained declarations and designated initializers.

C++17 uses compiler intrinsics for the bit operations available in C++20.
With an older compiler that lacks `__builtin_bit_cast`, such as GCC 8–10,
use trivially default-constructible keys and values. The library then copies
the bytes into a live object. See [the type rules](Reference.md#choosing-a-representation).

## Choosing the target

Use **one version, one language standard and one set of target options**
for every translation unit that includes IkeaHT in a program.
The compiler selects instructions at build time. For a heterogeneous
fleet, select the baseline supported
by every target CPU. For a single deployment, the compiler's native
target can exploit a wider vector unit.

| Build | Where the options come from |
|---|---|
| CMake | The application or toolchain file sets the target. `ikea::ht` adds no architecture flags. |
| GNU Make | `TARGET` defaults to `-march=native` for local checks. Change `BUILD` when changing compiler, target, flags or benchmark dependencies. |
| Several ISA variants in one application | Confine the table and operations on it to one consistently compiled component. Pass ordinary key and value columns across that boundary. |

The language standard and target macros change inline definitions.
Letting the linker choose between inconsistent definitions violates the
one-definition rule.
Link order cannot make that safe. The package has no runtime dispatcher.
Inlining, LTO, link order and the actual call sites all affect where hot
instructions end up.

`ht::version` identifies the source release. The public declarations
are in `<ikea/ht.hpp>`, `<ikea/ht/types.hpp>` and `<ikea/ht/span.hpp>`.
Names under `detail` are implementation details. Interfaces may change
before a stable release. Recompile all consumers together on upgrade. There is no
stable ABI, persistence format or guarantee of identical routing across
releases. Save original keys and values for rebuilding an index.

## Testing a build

The contract tests, consumer link checks and executable examples run
offline. From the project root, run the following with CMake 3.21 or
later. The commands work with both single- and multi-configuration
generators.

```sh
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17
cmake --build build/cmake --config Release --parallel 4
ctest --test-dir build/cmake -C Release --output-on-failure
```

Pass `-DCMAKE_CXX_STANDARD=20` to test C++20. With GNU Make,
`make -j4 test examples` uses C++20 and the local target. Set `STD=17`
for C++17. The default build directories are separate. This example
tests a baseline x86-64 build on Linux.

```sh
make -j4 CXX=g++ STD=17 TARGET=-march=x86-64 BUILD=build/baseline test examples
make CXX=g++ STD=17 diagnostics
```

The second command also needs Python. It compiles small client mistakes
and checks the resulting messages. The [test guide](../tests/README.md)
connects each guarantee to its suite and covers the sanitizers.

To see how the library performs on the machine and compiler at hand,
[compare it with Boost](../bench/README.md#against-boost). This needs
Python 3.11 and the Boost headers.

## What does a linked client cost?

The code size depends on which operations a program binds. These are
the `.text` bytes of two object files built with `-O3 -DNDEBUG -march=native`
on a Ryzen 9700X.

| Program | Clang 21 C++17 | Clang 21 C++20 | GCC 15 C++17 | GCC 15 C++20 |
|---|---:|---:|---:|---:|
| [Count](../examples/count.cpp), two operations on one map | 64,695 | 64,521 | 100,849 | 101,955 |
| [Benchmark](../bench/ikeaht.cpp), every operation, teams and freezing | 88,181 | 87,793 | 115,425 | 113,796 |

[Compare both standards](../bench/README.md#comparing-c-standards) with
`bench/bench.py . --base-std 20 --std 17` to see the second row on your
compiler. Each further pair of key and value types gets
its own copy of the code it uses. So does each lambda, even if its body
matches another. Binding an operation once and calling it from
several places costs less than binding the same lambda body twice.

## Checked configurations

The main targets are x86-64 and AArch64 Linux. The
[continuous checks](../.github/workflows/check.yml) build both C++17 and
C++20 on Linux, macOS and Windows. The table also includes earlier C++20
checks. Minimum compiler versions remain open.
The [performance guide](Performance.md#how-these-were-measured)
identifies the machines and flags used for timing.

| Target | Coverage |
|---|---|
| Linux x86-64 | C++17 with GCC 8–10 and Clang 10. Both standards with GCC 11, 13 and 15 and Clang 18 and 21, including libc++ and libstdc++ with Clang 21. Native tests and examples on a Ryzen 9700X at baseline, v2, v3 and native targets. Address, undefined behavior and thread sanitizers with Clang 21. |
| Linux AArch64 | Native tests, examples and benchmarks on Graviton4 with Clang 21. Armv8-A executables from GCC 15 and Clang 21 under QEMU. |
| macOS Arm64 | Both standards with Apple Clang 17 and libc++ on macOS 15. Apple Clang 15 and Homebrew Clang 21 on M1 Pro. |
| Windows x64 | MSVC 19.44, clang-cl 19.1 and Zig 0.15.2 MinGW clients on [Windows Server 2022](../.github/workflows/windows.yml). |
| Windows Arm64 | Cross-compiled objects and both consumer link orders with Zig. No runtime check. |
| WASI | Single-worker tests and both link orders under Wasmtime with WebAssembly exceptions, scalar and SIMD128. Browser and threaded WASM are unverified. |

For a port, start with `tests/kernels.cpp`. Exercise both the baseline path
and the target's widest available SIMD path. Then run the other
[suites](../tests/README.md) with the deployment allocator. Check that the
selected target and C++ runtime match the application's own build before
comparing throughput.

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
