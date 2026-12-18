// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include "adapter.hpp"

int main(int argc, char** argv) {
  using namespace lab::slice;
  constexpr Participant participants[] = {
      {"ikeaht", ikeaht},
      {"boost", flat_map},
  };
  return run(argc, argv, participants);
}
