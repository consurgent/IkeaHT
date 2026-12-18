// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstddef>
#include <ikea/ht.hpp>
#include <iostream>

namespace ht = ikea::ht;

struct Request {
  unsigned customer;
  bool needs_price;
  unsigned price = 0;
};

int main() {
  ht::table<unsigned, unsigned> rates;
  {
    auto h = rates.prepare();
    auto set = h.bind(ht::op::set);
    set(7, 42);
    set(9, 51);
    h.close();
    while (rates.pending())
      rates.progress();
    if (!h.outcome())
      return 1;
  }

  // Each tick can receive unrelated requests. Store their addresses
  // before submitting because a result may arrive inside get().
  std::array<Request, 5> inbox{{{7, true}, {9, false}, {9, true}, {7, true}, {23, true}}};
  std::array<Request*, inbox.size()> waiting{};
  std::size_t count = 0;
  auto h = rates.prepare();
  auto get = h.bind(ht::op::get, [&](auto r) {
    constexpr unsigned standard_rate = 65;
    waiting[r.index]->price = r.found ? r.value : standard_rate;
  });
  auto on_request = [&](Request& request) {
    if (request.needs_price) {
      waiting[count++] = &request;
      get(request.customer);
    }
  };

  for (auto& request : inbox)
    on_request(request);
  h.close();  // End of tick. Close even a short group to release it.
  while (rates.pending())
    rates.progress();
  if (!h.outcome())
    return 1;

  constexpr unsigned expected[] = {42, 0, 51, 42, 65};
  for (std::size_t i = 0; i < inbox.size(); ++i)
    if (inbox[i].price != expected[i])
      return 1;
  std::cout << count << " requests priced\n";
}
