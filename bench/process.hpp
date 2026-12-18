// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <fstream>
#include <stdexcept>
#include <string>

#include "case.hpp"

namespace lab {
inline Word resident() {
  std::ifstream in("/proc/self/smaps_rollup");
  for (std::string row; std::getline(in, row);)
    if (row.starts_with("Rss:"))
      return std::stoull(row.substr(4)) * 1024;
  throw std::runtime_error("cannot read process RSS from smaps_rollup");
}
inline rusage usage() {
  rusage usage{};
  check(!getrusage(RUSAGE_SELF, &usage), "cannot read peak RSS");
  return usage;
}

// Fork before launching threads. Each trial gets a fresh RSS high-water
// mark, independent of input preparation and the other participants.
template <class F>
void isolated(F run) {
  std::cout.flush();
  auto child = fork();
  check(child >= 0, "cannot create measurement process");
  if (!child) {
    try {
      run();
      std::cout.flush();
      std::_Exit(0);
    } catch (const std::exception& e) {
      std::cerr << "sample failed: " << e.what() << '\n';
      std::_Exit(1);
    }
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    check(errno == EINTR, "cannot wait for service sample");
  check(WIFEXITED(status) && !WEXITSTATUS(status), "invalid measurement");
}
}  // namespace lab
