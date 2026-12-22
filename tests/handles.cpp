// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0

// What a handle owes its user. Once it has accepted a request or been
// closed it completes exactly once, after every answer and after its
// callables are gone, however it was released and whoever released it.
// Before that it can go without a trace. Broken preconditions terminate
// with a diagnostic in every build.

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <ikea/ht.hpp>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "check.hpp"

namespace ht = ikea::ht;
using T = ht::table<unsigned, unsigned>;
using H = ht::handle<unsigned, unsigned>;
using R = ht::result<unsigned, unsigned>;

void drain(T& t) {
  while (t.pending())
    for (unsigned i = 0; i < t.workers(); ++i)
      t.progress(i);
}

// User code runs when a visitor is installed, called or destroyed. At each
// moment, end this handle or another one on the same worker in every way.
enum Moment { installing, visiting, destroying };
enum Action { shut, release, replace, fail };

struct Visitor {
  std::shared_ptr<int> token;
  std::function<void(Moment)> hook;
  unsigned* seen;  // One bit for each answer.
  Visitor(std::function<void(Moment)> h, unsigned* s)
      : token(std::make_shared<int>()), hook(std::move(h)), seen(s) {}
  Visitor(Visitor&& other) : token(std::move(other.token)), hook(other.hook), seen(other.seen) {
    hook(installing);
  }
  ~Visitor() {
    if (token)
      hook(destroying);
  }
  void operator()(R r) const {
    const auto bit = 1u << r.index;
    CHECK(r.key == 100 + r.index && !r.found && !(*seen & bit));
    *seen |= bit;
    hook(visiting);
  }
};

void release_at(Moment when, Action what, bool own, unsigned rows, ht::config config) {
  T t(config);
  struct Side {
    unsigned seen = 0;
    std::weak_ptr<int> callable;
    std::optional<ht::completion> end;
    std::optional<H> handle;
    std::vector<ht::binding<ht::op::get_t, unsigned>> get;
    bool closed = false;
    unsigned rows = 0;
  } sides[2];
  bool acted = false;
  auto spare = t.prepare();
  auto act = [&](Moment now) {
    auto& s = sides[own ? 0 : 1];
    if (now != when || acted || (!s.handle && what != fail))
      return;
    acted = true;
    if (what == fail)
      throw std::runtime_error("user code");
    if (what == shut) {
      s.closed = true;
      s.handle->close();
    } else {
      // An unused handle can take its place, and go again owing nothing.
      if (what == replace)
        *s.handle = std::move(spare);
      s.handle.reset();
    }
  };
  for (auto& s : sides)
    s.handle = t.prepare([&s](ht::completion c) noexcept {
      CHECK(!s.end && s.callable.expired());
      s.end = c;
    });
  for (auto& s : {&sides[1], &sides[0]}) {
    // Only the first side acts, on itself or on the second.
    Visitor visitor(s == &sides[0] ? std::function<void(Moment)>(act) : [](Moment) {}, &s->seen);
    s->callable = visitor.token;
    bool threw = false;
    try {
      s->get.push_back(s->handle->bind(ht::op::get, std::move(visitor)));
    } catch (const std::runtime_error&) {
      threw = true;
    }
    CHECK(threw == (s == &sides[0] && when == installing && what == fail));
    if (threw)
      s->get.push_back(s->handle->bind(ht::op::get, Visitor([](Moment) {}, &s->seen)));
    const unsigned n = s == &sides[0] ? rows : 3;
    for (; s->rows < n && !s->get[0].closed(); ++s->rows)
      CHECK(s->get[0](100 + s->rows) == s->rows);
  }
  for (auto& s : sides)
    if (s.handle && !s.get[0].closed()) {
      s.closed = true;
      s.handle->close();
      s.handle->close();
      CHECK(!s.handle->done());
    }
  { auto unused = std::move(spare); }
  drain(t);
  for (auto& s : sides) {
    CHECK(s.get[0].closed() && s.callable.expired());
    CHECK(s.end.has_value() == (s.closed || s.rows) && s.seen == (1u << s.rows) - 1);
    if (!s.end)
      continue;
    const bool threw = &s == &sides[0] && when == visiting && what == fail && rows;
    CHECK(s.end->submitted == s.rows && s.end->processed == s.rows && s.end->delivered == s.rows);
    CHECK(bool(*s.end) == !threw && bool(s.end->callback_error) == threw);
    if (s.handle)
      CHECK(s.handle->done() && s.handle->outcome().delivered == s.rows);
  }
}

// The handle keeps a visitor's exception until it goes. A binding does not.
void exceptions() {
  T t;
  std::weak_ptr<int> thrown;
  std::optional<H> h(t.prepare());
  auto get = h->bind(ht::op::get, [&](R) {
    auto object = std::make_shared<int>(7);
    thrown = object;
    throw object;
  });
  get(1);
  h->close();
  drain(t);
  auto moved = std::move(*h);
  CHECK(!h->done() && moved.done() && !thrown.expired());
  try {
    std::rethrow_exception(moved.outcome().callback_error);
  } catch (const std::shared_ptr<int>& object) {
    CHECK(*object == 7);
  }
  { auto last = std::move(moved); }
  CHECK(thrown.expired() && get.closed());
}

// Everything a driver calls is noexcept. Setup reports misuse by throwing.
void signatures() {
  T t;
  auto h = t.prepare();
  auto get = h.bind(ht::op::get, [](R) {});
  auto set = h.bind(ht::op::set);
  auto scan = h.bind(ht::op::scan, [](R) {});
  std::span<const unsigned> column;
  static_assert(noexcept(get(7u)) && noexcept(get(column)) && noexcept(get.closed()));
  static_assert(noexcept(set(7u, 1u)) && noexcept(set(column, column)) && noexcept(scan()));
  static_assert(noexcept(h.close()) && noexcept(h.done()) && noexcept(h.outcome()));
  static_assert(noexcept(t.progress(0)) && noexcept(t.pending()) && noexcept(t.settled()));
  static_assert(sizeof(ht::index_type) == 8);
  auto refuses = [](auto error, auto call) {
    try {
      call();
      CHECK(false);
    } catch (const decltype(error)&) {}
  };
  using std::invalid_argument, std::length_error, std::logic_error, std::out_of_range;
  refuses(out_of_range(""), [&] { (void)t.prepare(1); });
  refuses(out_of_range(""), [&] { t.maintain(1); });
  h.close();
  refuses(logic_error(""), [&] { h.bind(ht::op::set); });
  drain(t);
  refuses(logic_error(""), [&] { h.bind(ht::op::set); });
  refuses(invalid_argument(""), [&] { (void)t.freeze(0); });
  refuses(invalid_argument(""), [&] { (void)t.resize_shards(0); });
  refuses(invalid_argument(""), [&] { (void)t.resize_shards(t.max_shards() + 1); });
  CHECK(t.freeze(3) && t.freeze(3) && !t.freeze(2));
  auto reader = t.prepare(2);
  refuses(logic_error(""), [&] { reader.bind(ht::op::set); });
  refuses(logic_error(""), [&] { (void)t.routing(); });
  for (auto c :
       {ht::config{.probe_width = 0}, ht::config{.probe_width = 257}, ht::config{.workers = 0},
        ht::config{.box_capacity = 0}, ht::config{.box_capacity = 257}, ht::config{.credits = 1}})
    refuses(invalid_argument(""), [&] { T bad(c); });
  for (auto c :
       {ht::config{.workers = 2, .transport_budget = 0},
        ht::config{.workers = 1024, .credits = ~0u}, ht::config{.initial_capacity = SIZE_MAX}})
    if (c.initial_capacity == 0 || sizeof(std::size_t) > 4)
      refuses(length_error(""), [&] { T bad(c); });
  T single({.transport_budget = 0});
  refuses(length_error(""), [&] { (void)single.resize_shards(2); });
  CHECK(single.workers() == 1 && !single.stats().transport_bytes);
}

// Start just below the last index instead of submitting 2^64 requests.
void last_index() {
  using namespace ht::detail;
  Team team({.probe_width = 4}, true);
  auto& w = team.at(0);
  auto finish = [](ht::completion) noexcept {};
  Listener<decltype(finish)> session(w, finish);
  auto& status = session.status;
  status.submitted = status.processed = status.delivered = ht::no_index - 7;
  unsigned seen = 0;
  auto visit = [&](R r) { CHECK(r.index == ht::no_index - 7 + seen++); };
  Operation<unsigned, unsigned, ht::op::get_t, Silent, decltype(visit)> get(session, Silent{},
                                                                            visit);
  Word keys[2]{};
  for (unsigned i = 0; i < 6; ++i)
    CHECK(Worker::append<false>(session, &get, i, 0) == ht::no_index - 7 + i);
  CHECK(w.submit(get, Words(keys)) == ht::no_index);
  CHECK(status.submission_error == ht::rejection::index_limit);
  CHECK(w.submit(get, Words(keys, 1)) == ht::no_index - 1);
  CHECK(w.submit(get, Words(keys, 1)) == ht::no_index);
  CHECK(w.traverse(get, ht::scan_scope::all) == ht::no_index);
  while (w.progress()) {}
  CHECK(seen == 7 && status.submitted == ht::no_index && status.processed == ht::no_index);
  CHECK(status.delivered == ht::no_index && !status);
}

// Each of these is a mistake in the caller. The library has to notice it,
// say so and terminate. Run one per process and compare the diagnostic.
constexpr auto closed = "submission on a closed handle";
constexpr auto reentry = "cannot reenter an active worker";
constexpr auto incomplete = "outcome requires a completed handle";
const std::map<std::string, std::pair<const char*, void (*)(T&, H&)>> mistakes{
    {"unknown-worker",
     {"progress requires a worker on the current team", [](T& t, H&) { t.progress(1); }}},
    {"pending-table",
     {"destroying a table with unfinished sessions",
      [](T&, H&) {
        auto t = std::make_unique<T>();
        auto h = t->prepare();
        t.reset();
      }}},
    {"open-outcome", {incomplete, [](T&, H& h) { (void)h.outcome(); }}},
    {"moved-outcome",
     {incomplete,
      [](T& t, H& h) {
        h.close();
        drain(t);
        auto moved = std::move(h);
        (void)h.outcome();
      }}},
    {"closed-row",
     {closed,
      [](T&, H& h) {
        auto set = h.bind(ht::op::set);
        h.close();
        set(1, 2);
      }}},
    {"closed-span",
     {closed,
      [](T&, H& h) {
        auto erase = h.bind(ht::op::erase);
        h.close();
        erase(std::span<const unsigned>{});
      }}},
    {"closed-scan",
     {closed,
      [](T&, H& h) {
        auto scan = h.bind(ht::op::scan, [](R) {});
        h.close();
        scan();
      }}},
    {"closed-after-table",
     {closed,
      [](T&, H&) {
        auto t = std::make_unique<T>();
        auto set = t->prepare().bind(ht::op::set);
        t.reset();
        set(1, 2);
      }}},
    {"drive-from-visitor",
     {reentry,
      [](T& t, H& h) {
        h.bind(ht::op::get, [&](R) { t.progress(); })(1);
        h.close();
        drain(t);
      }}},
    {"submit-from-visitor",
     {reentry,
      [](T& t, H& h) {
        auto set = h.bind(ht::op::set);
        h.bind(ht::op::get, [&](R) { set(1, 2); })(1);
        h.bind(ht::op::erase)(1);
        h.close();
        drain(t);
      }}},
    {"drive-from-finish",
     {reentry,
      [](T& t, H&) {
        t.prepare([&](ht::completion) noexcept { t.maintain(); }).close();
        drain(t);
      }}},
};

int check_mistake(const std::string& name, const std::string& log) {
  static std::string output, expected;
  output = log;
  expected = std::string("IkeaHT: ") + mistakes.at(name).first + "\n";
  CHECK(std::freopen(log.c_str(), "w", stderr));
  std::set_terminate([] {
    char line[128]{};
    if (auto* f = std::fopen(output.c_str(), "r")) {
      (void)!std::fgets(line, sizeof(line), f);
      std::fclose(f);
    }
    std::_Exit(expected == line ? EXIT_SUCCESS : EXIT_FAILURE);
  });
  T t;
  auto h = t.prepare();
  mistakes.at(name).second(t, h);
  std::_Exit(EXIT_FAILURE);
}

int main(int argc, char** argv) {
  const std::string self = argv[0], log = self + ".log";
  if (argc == 2)
    return check_mistake(argv[1], log);
  for (auto when : {installing, visiting, destroying})
    for (auto what : {shut, release, replace, fail})
      for (bool own : {true, false})
        for (unsigned rows : {0u, 1u, 9u})
          for (auto config : {ht::config{.probe_width = 1}, ht::config{.probe_width = 4},
                              ht::config{}, ht::config{.workers = 2, .box_capacity = 4}})
            if (what != fail || when != destroying)
              release_at(when, what, own, rows, config);
  exceptions();
  signatures();
  last_index();
  for (auto& [name, mistake] : mistakes)
    if (std::system(("\"" + self + "\" " + name).c_str())) {
      std::fprintf(stderr, "expected %s to end with \"%s\"\n", name.c_str(), mistake.first);
      return EXIT_FAILURE;
    }
  std::remove(log.c_str());
}
