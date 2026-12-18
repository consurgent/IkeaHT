// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include "grouping.hpp"
#include "identification.hpp"
#include "join.hpp"
#include "traversal.hpp"

int main(int argc, char** argv) try {
  auto c = lab::parse<lab::Workload>(argc, argv);
  if (c.job == "group") {
    lab::Grouping groups(c);
    groups.prepare_reference();
    lab::run(groups);
  } else if (c.job == "join")
    lab::run(lab::Join(c));
  else if (c.job == "bfs")
    lab::run(lab::Traversal(c));
  else
    lab::run(lab::text::Identification(c));
} catch (const std::exception& e) {
  std::cerr << "applications: " << e.what() << '\n';
  return 2;
}
