# IkeaHT

A C++20 hash table for streams of fixed-width keys. The
[counting example](examples/count.cpp) binds an update and a
lookup, queues requests and drives the handle to completion.

Use a little-endian Linux target. All translation units that
include IkeaHT must use the same instruction set options.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Copyright 2026 Ashton Six. Licensed under [Apache 2.0](LICENSE).
