# Measuring performance

```sh
bench/bench.py                     # the working tree against the last commit
bench/bench.py main                # against another revision
bench/bench.py main op=get hit=50  # just these workloads
```

This takes a minute and needs only a compiler and Python 3.11. Start
here for any change that could affect speed or size. The answer covers
code size, elapsed time, CPU time and memory, over table sizes from 64
entries to six million.

It draws workloads evenly from [every axis](bench.py), so it finds
regressions in places you didn't think to look. Both versions get the same
inputs in fresh processes. A second copy of the old version shows the
noise. Half the time goes on the broad sample. The rest measures
whatever stood out again, on fresh inputs, because the largest of many
noisy differences is mostly luck. Give it longer with `--seconds 300`.

Each region it reports is also a command. To look closer at
`op=group order=linear`, pass those words back. Fix every axis and it
stops as soon as the ratio is within 1%.

**If your question isn't covered, add a level or an axis** to `SPACE` in
[`bench.py`](bench.py) and to `Input` in [`probe.cpp`](probe.cpp). Every
later change will meet it too. A separate driver answers once and is
forgotten. The tool lists what it doesn't cover at the end of each run.

## Against Boost

```sh
bench/bench.py boost --boost /path/to/boost_1_90_0
```

[`boost.cpp`](boost.cpp) uses `unordered_flat_map` for one worker and for
shared reads, and `concurrent_flat_map` for shared writes. In a
comparison with Boost each map can also use fewer workers than its budget,
and gets the fastest result. To compare with another map, implement the
short [`Index`](index.hpp) interface.

## A single workload

`probe.cpp` runs one workload in one process, checks every answer and
prints one line. Build it through `bench.py`, which leaves the latest
programs in `build/bench`. Then run one under `perf` or a debugger:

```sh
perf record build/bench/probe-* op=add entries=30000 hot=30
```

`trace=1` prints memory and the longest pause as a table fills.

## Published numbers

`bench/publish.py "Ryzen 9700X"` measures everything that the
documentation quotes and writes one file to [`results`](results). Each
comparison runs until its middle three ratios agree within 5%, or for
seven rounds. That takes about ten minutes.
`bench/report.py` then redraws the figures and rewrites the tables in the
[performance guide](../docs/Performance.md). Don't edit those by hand.

Use an idle machine and publish from a clean commit. A shared or virtual
machine can move results by more than most changes do. The null comparison
in `bench.py` shows by how much.
