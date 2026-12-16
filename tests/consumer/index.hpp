// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <ikea/ht.hpp>

namespace ht = ikea::ht;
using Index = ht::table<unsigned, unsigned>;
inline constexpr unsigned rows = 2 * 1024 * 26 + 1;

ht::handle<unsigned, unsigned> build(Index& t, bool& finished);
void verify(Index& t);
