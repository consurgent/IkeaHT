// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#include "index.hpp"

#if __has_include(<boost/unordered/concurrent_flat_map.hpp>)
#include <boost/unordered/concurrent_flat_map.hpp>
#include <boost/unordered/unordered_flat_map.hpp>
#include <mutex>

namespace bench {
namespace {
// Count the blocks requested, including Boost's control storage.
template <class T>
struct Counted {
  using value_type = T;
  std::atomic_size_t* used;
  explicit Counted(std::atomic_size_t* bytes) : used(bytes) {}
  template <class U>
  Counted(const Counted<U>& x) : used(x.used) {}
  T* allocate(std::size_t n) {
    *used += n * sizeof(T);
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, std::size_t n) noexcept {
    *used -= n * sizeof(T);
    std::allocator<T>{}.deallocate(p, n);
  }
  bool operator==(const Counted& other) const { return used == other.used; }
  bool operator!=(const Counted& other) const { return !(*this == other); }
};
template <template <class...> class Map>
using Table =
    Map<Word, Word, boost::hash<Word>, std::equal_to<Word>, Counted<std::pair<const Word, Word>>>;

template <class Map>
struct Base : Index {
  std::atomic_size_t used{0};
  Map map{typename Map::allocator_type(&used)};
  explicit Base(const Shape& s) {
    if (s.reserve)
      map.reserve(s.reserve);
  }
  // Boost answers each call at once, so a short window only adds a loop.
  template <class F>
  static void rows(const Work& x, F use) {
    x.each(64, [&](std::size_t i, std::size_t n) {
      for (auto j = i; j < i + n; ++j)
        use(j);
    });
  }
  std::size_t size() override { return map.size(); }
  std::size_t bytes() override { return sizeof(map) + used; }
};

// One worker, or any number of readers.
struct Flat final : Base<Table<boost::unordered_flat_map>> {
  using Base::Base;
  std::mutex writer;
  void apply(unsigned, Work& x) override {
    auto get = [&](std::size_t i) {
      auto it = std::as_const(map).find(x.keys[i]);
      x.out[i] = it == map.end() ? 0 : it->second;
    };
    if (x.verb == Verb::get)
      return rows(x, get);
    std::lock_guard hold(writer);
    if (x.verb == Verb::add && x.present)
      rows(x, [&](std::size_t i) { ++map.find(x.keys[i])->second; });
    else if (x.verb == Verb::add)
      rows(x, [&](std::size_t i) { ++map[x.keys[i]]; });
    else if (x.verb == Verb::set)
      rows(x, [&](std::size_t i) { map.insert_or_assign(x.keys[i], x.values[i]); });
    else if (x.verb == Verb::erase)
      rows(x, [&](std::size_t i) { map.erase(x.keys[i]); });
    else
      rows(x, [&](std::size_t i) {
        if (x.adds(i))
          ++map.find(x.keys[i])->second;
        else
          get(i);
      });
  }
  void scan(unsigned w, Pairs& output) override {
    if (!w)
      output.insert(output.end(), map.begin(), map.end());
  }
};

// Several workers, at least one of them writing.
struct Concurrent final : Base<Table<boost::concurrent_flat_map>> {
  using Base::Base;
  void apply(unsigned, Work& x) override {
    auto increment = [](auto& p) { ++p.second; };
    auto get = [&](std::size_t i) {
      x.out[i] = 0;
      map.cvisit(x.keys[i], [&](const auto& p) { x.out[i] = p.second; });
    };
    if (x.verb == Verb::get)
      rows(x, get);
    else if (x.verb == Verb::add && x.present && x.window > 1)
      x.each(1, [&](std::size_t i, std::size_t n) {
        map.visit(x.keys.begin() + i, x.keys.begin() + i + n, increment);
      });
    else if (x.verb == Verb::add && x.present)
      rows(x, [&](std::size_t i) { map.visit(x.keys[i], increment); });
    else if (x.verb == Verb::add)
      rows(x, [&](std::size_t i) { map.try_emplace_or_visit(x.keys[i], Word{1}, increment); });
    else if (x.verb == Verb::set)
      rows(x, [&](std::size_t i) { map.insert_or_assign(x.keys[i], x.values[i]); });
    else if (x.verb == Verb::erase)
      rows(x, [&](std::size_t i) { map.erase(x.keys[i]); });
    else
      rows(x, [&](std::size_t i) {
        if (x.adds(i))
          map.visit(x.keys[i], increment);
        else
          get(i);
      });
  }
  void scan(unsigned w, Pairs& output) override {
    if (!w)
      map.cvisit_all([&](const auto& p) { output.push_back(p); });
  }
};
}  // namespace
std::unique_ptr<Index> boost(const Shape& s) {
  if (s.workers == 1 || s.reads)
    return std::make_unique<Flat>(s);
  return std::make_unique<Concurrent>(s);
}
}  // namespace bench
#else
std::unique_ptr<bench::Index> bench::boost(const Shape&) {
  throw std::runtime_error("built without Boost.Unordered 1.90");
}
#endif
