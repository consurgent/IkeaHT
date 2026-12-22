# Checking the library

Run `make -j4 test examples` from the repository root, or use the
[CMake build](../docs/Integration.md#testing-a-build). These checks need no Boost
installation, Python, external input or network access. The checks evaluate each
condition once in every build. Failures report the source file, line and
condition. Set `CXX` to the compiler under test. With Python installed,
`make test-diagnostics` also compiles a good client and checks that
invalid programs fail for the intended reasons.

The programs separate public guarantees from assumptions inside the
implementation. Start with the one that describes the behavior in question.

| Question | Checks |
| --- | --- |
| Do a map and a set give the same answers across individual requests and spans? | [Columns and operands](columns.cpp), [mixed streams against a reference](stream.cpp) |
| Can the same logical requests cross different wave sizes, box capacities, failures and team changes? | [Seeded handoff between owners](handoff.cpp) |
| What survives closing, moving or destroying a handle or binding? | [Nonthrowing execution, indices, ownership, reentry and callback-driven close](lifetime.cpp) |
| Can grouping change the number of results or their indices? | [Grouping, reconstruction, ordered access and backlog](reduction.cpp) |
| Can a producer stop serving peers? | [Mutable progress, routing, slow receivers and credit bounds](team.cpp), [independent readers after freeze](freeze.cpp) |
| Can the example drain when startup or submission fails? | [Partial launch, early exit, unwinding and safe delivery](driver.cpp) exercise the [parallel driver](../examples/drivers.hpp) |
| Can workers divide a scan or stop one without losing later work? | [Partition coverage, stopping and invalidation](scan.cpp), [credit reuse across owners](team.cpp) |
| Does growth preserve answers? When does the table buy another byte? | [Generation changes, isolated exceptions and stopped replacements](growth.cpp) |
| What happens when allocation fails during delivery or migration? | [Injected failures, whole waves against a reference, retry and handoff](retry.cpp) |
| Can a second translation unit safely take over? | [Produce](consumer/build.cpp) and [finish](consumer/main.cpp) with a live session, then reassign during growth and read after freeze. Link in both orders. |
| Are the storage primitives exact? | [Reversibility, masks, collisions and edits](geometry.cpp), [packing, live counts, back yards and pages](storage.cpp), [lane selection and migration](transfer.cpp) |

For a single failing check, build its executable and run it directly.
For example, `make build/test-retry && ./build/test-retry` runs the
allocation checks outside the rest of the suite. They replace allocation
functions in their own executable. Keep those replacements private
to that process.

The [driver contract cases](violations.txt) run one deliberate mistake
per process. The [test handler](violation.hpp) intercepts termination
only at the selected call, and the runner checks the diagnostic.
For example, `build/test-lifetime pending-outcome` exercises a premature
outcome query. These checks cover release builds too. The ordinary
lifetime and retry programs check the recoverable failures separately.

Run `build/test-handoff 724839` to replay the default stream or supply
another nonzero 32-bit seed. It interleaves two handles on disjoint keys,
changes the owner count after growth, injects a visitor failure and
verifies every prior value and the final frozen scan. It runs the same
operations as individual submissions and spans with two wave and box
sizes. The seed fixes the inputs and service choices. The OS can still
schedule peer threads differently. On a stall the team test reports
the number of pending sessions and which drivers are still submitting
or draining. Storage statistics require quiescence and cannot safely be
queried by a watchdog.

## Independent builds

Use separate output trees for different options and targets. The
[CI workflow](../.github/workflows/check.yml) gives the sanitizer
commands. The thread check uses a shared Clang runtime so the test
allocator and sanitizer can coexist. Check that the selected compiler
has that runtime installed.

The [survey](../bench/README.md) has its own checks. `make test-survey`
exercises the workload generator and analysis. `make test-benchmark`
also runs all eleven jobs through real linked drivers with their answer
checks, including native Boost calls. These two targets need the
dependencies listed in the survey guide. Passing a small workload
checks the caller and the accounting. Use a separate measured run
to draw performance conclusions.
