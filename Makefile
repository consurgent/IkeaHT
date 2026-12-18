# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

CXXFLAGS ?= -O3
BUILD ?= build
# Reuse the headers checked and unpacked by evaluate.py --fetch-boost.
BOOST ?= $(if $(wildcard build/boost_1_90_0/boost/version.hpp),build/boost_1_90_0,/usr/include)
CXXSTD := -std=c++20 -pthread
WARN := -Wall -Wextra -Wpedantic
TARGET ?= -march=native
.PHONY: all help operators benchmark peers test-benchmark check-boost dist
.PHONY: test examples format-check test-survey test-diagnostics
all: test examples

help:
	@printf '%s\n' \
	  'make                   Run tests and examples (C++20 and threads)' \
	  'make test-diagnostics  Check compiler diagnostics (Python 3)' \
	  'make test-survey       Check traces and reporting (Python 3.11+)' \
	  'make operators         Build Boost 1.90 comparisons on Linux or macOS' \
	  'make benchmark         Add the Linux service measurements' \
	  'make peers             Add Abseil and Folly to the single-worker driver' \
	  'make test-benchmark    Run all jobs with answer and accounting checks' \
	  'make format-check      Check formatting with clang-format-21 and ruff' \
	  'make dist              Package source and vendored headers, check local links' \
	  'Set BOOST to the directory containing boost/. See bench/README.md.' \
	  'Use a fresh BUILD directory when changing compiler, target or flags.'

dist:
	python3 tools/package.py "$(BUILD)/dist"

operators: $(addprefix $(BUILD)/benchmark/,slice ownership applications)
benchmark: operators $(BUILD)/benchmark/service $(BUILD)/benchmark/trajectory
test-benchmark: benchmark
	python3 tools/check_callers.py $(BUILD)

check-boost:
	@for h in concurrent_flat_map unordered_flat_map unordered_flat_set; do \
	  test -f "$(BOOST)/boost/unordered/$$h.hpp" || { \
	    echo "Set BOOST to the Boost include directory (missing $(BOOST)/boost/unordered/$$h.hpp). See bench/README.md." >&2; exit 1; }; \
	done

COMPILE = $(CXX) $(CPPFLAGS) $(CXXSTD) $(CXXFLAGS) $(WARN) $(TARGET)
MEASURE = $(COMPILE) -DNDEBUG
LINK = $(CXX) $(CXXSTD) $(CXXFLAGS) $(TARGET) $(LDFLAGS)
HEADERS := $(shell find include -name '*.hpp' 2>/dev/null)
OP_HEADERS := $(wildcard bench/*.hpp) Makefile

$(BUILD)/ownership.o $(BUILD)/applications.o: $(BUILD)/%.o: bench/%.cpp $(OP_HEADERS) | check-boost
	@mkdir -p $(@D)
	$(MEASURE) -isystem "$(BOOST)" -c $< -o $@

$(BUILD)/engine.o: bench/engine.cpp bench/engine.hpp bench/selection.hpp $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(MEASURE) -Iinclude -c $< -o $@

$(BUILD)/benchmark/ownership $(BUILD)/benchmark/applications: $(BUILD)/benchmark/%: $(BUILD)/%.o $(BUILD)/engine.o
	@mkdir -p $(@D)
	$(LINK) $^ $(LDLIBS) -o $@

$(BUILD)/benchmark/service: bench/service.cpp $(OP_HEADERS) $(HEADERS) | check-boost
	@mkdir -p $(@D)
	$(MEASURE) -Iinclude -isystem "$(BOOST)" $(LDFLAGS) $< $(LDLIBS) -o $@

$(BUILD)/benchmark/trajectory: bench/trajectory.cpp $(BUILD)/engine.o $(OP_HEADERS) $(HEADERS) | check-boost
	@mkdir -p $(@D)
	$(MEASURE) -Iinclude -isystem "$(BOOST)" $(LDFLAGS) $< $(BUILD)/engine.o $(LDLIBS) -o $@

SLICE := $(BUILD)/slice-compare.o $(BUILD)/slice-input.o $(BUILD)/slice-subject.o
SLICE_HEADERS := bench/slice/adapter.hpp bench/case.hpp bench/counters.hpp bench/engine.hpp Makefile

$(BUILD)/slice-compare.o: bench/slice/compare.cpp bench/slice/native.hpp bench/competitors.hpp $(SLICE_HEADERS) | check-boost
	@mkdir -p $(@D)
	$(MEASURE) -isystem "$(BOOST)" -c $< -o $@

$(BUILD)/slice-input.o: bench/slice/input.cpp $(SLICE_HEADERS)
	@mkdir -p $(@D)
	$(MEASURE) -c $< -o $@

$(BUILD)/slice-subject.o: bench/slice/subject.cpp $(SLICE_HEADERS) $(HEADERS)
	@mkdir -p $(@D)
	$(MEASURE) -Iinclude -c $< -o $@

$(BUILD)/benchmark/slice: bench/slice/main.cpp $(SLICE)
	@mkdir -p $(@D)
	$(MEASURE) $(LDFLAGS) $^ $(LDLIBS) -o $@

PEER_FLAGS ?= $(shell pkg-config --cflags absl_flat_hash_map)
PEER_LIBS ?= -lfolly $(shell pkg-config --libs absl_flat_hash_map)
peers: $(BUILD)/benchmark/peers

$(BUILD)/benchmark/peers: bench/slice/peers.cpp $(SLICE)
	@mkdir -p $(@D)
	$(MEASURE) -isystem "$(BOOST)" $(PEER_FLAGS) $(LDFLAGS) $^ $(PEER_LIBS) $(LDLIBS) -o $@

TESTS := $(patsubst tests/%.cpp,$(BUILD)/test-%,$(wildcard tests/*.cpp))
TESTS += $(BUILD)/consumer-forward $(BUILD)/consumer-reverse
test-diagnostics:
	python3 tests/diagnostics.py --cxx "$(CXX)"

test-survey: $(BUILD)/check-trace
	$<
	python3 -m unittest discover -s tools

$(BUILD)/check-trace: bench/check_trace.cpp bench/grams.hpp tests/check.hpp bench/case.hpp bench/trace.hpp bench/selection.hpp bench/counters.hpp bench/engine.hpp bench/slice/input.cpp bench/slice/adapter.hpp Makefile
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) $< bench/slice/input.cpp $(LDLIBS) -o $@

test: $(TESTS)
	@set -e; for t in $(TESTS); do echo "Running $$t"; "$$t"; done
	@set -e; while read -r program case_name diagnostic; do \
	  log=$$("$(BUILD)/test-$$program" "$$case_name" 2>&1) && \
	    printf '%s\n' "$$log" | grep -qF "IkeaHT: $$diagnostic" || \
	    { echo "Failed contract check $$case_name: $$log" >&2; exit 1; }; \
	done < tests/violations.txt

$(BUILD)/consumer-%.o: tests/consumer/%.cpp tests/consumer/index.hpp $(HEADERS) tests/check.hpp Makefile
	@mkdir -p $(@D)
	$(COMPILE) -Iinclude -c $< -o $@

$(BUILD)/consumer-forward: $(BUILD)/consumer-build.o $(BUILD)/consumer-main.o
$(BUILD)/consumer-reverse: $(BUILD)/consumer-main.o $(BUILD)/consumer-build.o
$(BUILD)/consumer-forward $(BUILD)/consumer-reverse:
	$(LINK) $^ $(LDLIBS) -o $@

$(BUILD)/test-driver $(BUILD)/example-parallel $(BUILD)/example-recovery: examples/drivers.hpp
$(BUILD)/test-lifetime $(BUILD)/test-team $(BUILD)/test-freeze: tests/violation.hpp

$(BUILD)/test-%: tests/%.cpp $(HEADERS) Makefile tests/check.hpp
	@mkdir -p $(@D)
	$(COMPILE) -Iinclude $(LDFLAGS) $< $(LDLIBS) -o $@

examples: $(patsubst examples/%.cpp,$(BUILD)/example-%,$(wildcard examples/*.cpp))
	@set -e; for t in $^; do $$t; done

$(BUILD)/example-%: examples/%.cpp $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(COMPILE) -Iinclude $(LDFLAGS) $< $(LDLIBS) -o $@

format-check:
	clang-format-21 --dry-run --Werror $(HEADERS) $(wildcard tests/*pp tests/consumer/*pp examples/*pp) bench/*.cpp bench/*.hpp bench/slice/*pp
	ruff format --check tools tests
	ruff check tools tests
