// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdio>
#include <cstdlib>

namespace test {
[[noreturn]] inline void fail(const char* expression, const char* file, int line) noexcept {
  std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
  std::fflush(stderr);
  std::abort();
}
}  // namespace test

// Evaluate once in every build, including the release configuration under test.
#define CHECK(expression)                            \
  do {                                               \
    if (!(expression))                               \
      ::test::fail(#expression, __FILE__, __LINE__); \
  } while (false)
