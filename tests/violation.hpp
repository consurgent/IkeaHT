// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdlib>
#include <exception>
#include <string_view>

#include "check.hpp"

namespace test {
// Run a single deliberate mistake in its own invocation. The test
// runner also checks stderr so an unrelated termination cannot pass.
inline std::string_view mistake;
template <class F>
void violate(std::string_view name, F&& call) {
  if (name != mistake)
    return;
  std::set_terminate([] { std::_Exit(std::current_exception() ? EXIT_FAILURE : EXIT_SUCCESS); });
  call();
  CHECK(false);
}
}  // namespace test
