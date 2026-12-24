# Checking the library

Run `make -j4 test examples` from the repository root, or use the
[CMake build](../docs/Integration.md#testing-a-build). It takes a few
seconds after compiling and needs no Boost, Python or input files.
Set `CXX` to the compiler under test. Make uses C++20 by default.
Run `make -j4 STD=17 test examples` for C++17 and `make STD=17 diagnostics`
to check invalid clients. The C++17 executables go in `build/cxx17/`
unless you override `BUILD`. Both `diagnostics.py` and `mutate.py` accept
`--std 17` when invoked directly.

Each suite states one property and tries hard to break it.

| Property | Suite |
| --- | --- |
| Every handle's requests act as if they ran alone and in order. The table ends up holding the result. | [`model.cpp`](model.cpp) |
| A handle completes exactly once, however it ends and whoever ends it. Misuse terminates with a diagnostic. | [`handles.cpp`](handles.cpp) |
| Packed and vectorized code agrees with the plain loop that defines it. | [`kernels.cpp`](kernels.cpp) |
| Work per call, repacking, transport and memory stay within bounds. | [`costs.cpp`](costs.cpp) |
| The example driver finishes when a thread or a submission fails. | [`driver.cpp`](driver.cpp) |
| Two translation units can share a table, linked in either order. | [`consumer/`](consumer) |
| Invalid programs fail to compile, and say why. | [`diagnostics.py`](diagnostics.py) |

Start with the model. It draws a table, a team and several concurrent
streams from a seed, with four pairs of key and value types. It mixes
all operations, sizes and ways to submit. It moves between teams, freezes
and thaws, drops handles, throws from visitors and fails a third of the
allocations. Afterwards it replays every stream against an ordinary map.
The run ends with a list of the states it visited, such as a scan that was
interrupted or a producer that waited for credit. It fails if one was
never reached. A failing trial prints its number.
`build/test-model 42` repeats trial 42.

**When you find a bug, widen the property that should have caught it.**
Add a choice to the model or a state it has to reach. A test of just
the one failure tells the next reader little about what must hold.

## Can the tests see a fault?

`make mutants` changes one operator, constant or statement in the headers
at a time and runs the suites on each result. It takes about two minutes
for 40 faults. A survivor is a gap, or a change that affects
only speed. Try it after changing the suites, or on the header you edited:

```sh
tests/mutate.py 60 --only overflow.hpp
```

It cannot judge a data race. The sanitizer builds in the
[CI workflow](../.github/workflows/check.yml) cover those. Run them after
changing the transport, the team or a migration. Use a separate `BUILD`
directory for each set of options.
