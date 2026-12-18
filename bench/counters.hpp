// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cerrno>
#include <cstdint>
#include <system_error>
#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace lab {
// One simultaneous group per worker. Ignore kernel mode and reject
// multiplexed groups rather than reweighting short intervals.
struct Counters {
  using Counts = std::array<std::uint64_t, 4>;
#if defined(__linux__)
  std::array<int, 4> files{-1, -1, -1, -1};
  void open() {
    unsigned i = 0;
    for (auto event : {PERF_COUNT_HW_CPU_CYCLES, PERF_COUNT_HW_INSTRUCTIONS,
                       PERF_COUNT_HW_BRANCH_INSTRUCTIONS, PERF_COUNT_HW_BRANCH_MISSES}) {
      perf_event_attr a{};
      a.type = PERF_TYPE_HARDWARE;
      a.size = sizeof(a);
      a.config = event;
      a.disabled = i == 0;
      a.exclude_kernel = a.exclude_hv = 1;
      a.read_format =
          PERF_FORMAT_GROUP | PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
      int fd = syscall(SYS_perf_event_open, &a, 0, -1, files[0], PERF_FLAG_FD_CLOEXEC);
      if (fd < 0)
        throw std::system_error(errno, std::generic_category(), "opening worker PMU counters");
      files[i++] = fd;
    }
  }
  ~Counters() {
    for (int fd : files)
      if (fd >= 0)
        close(fd);
  }
  void start() { ioctl(files[0], PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP); }
  Counts stop() {
    ioctl(files[0], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    struct {
      std::uint64_t count, enabled, running;
      Counts results;
    } v{};
    if (read(files[0], &v, sizeof(v)) != sizeof(v) || v.count != v.results.size() || !v.running ||
        v.running != v.enabled)
      throw std::runtime_error("PMU group unavailable or multiplexed");
    return v.results;
  }
#else
  void open() { throw std::runtime_error("pmu=1 needs Linux hardware counters"); }
  void start() {}
  Counts stop() { return {}; }
#endif
};
}  // namespace lab
