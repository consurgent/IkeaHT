# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

CXXFLAGS ?= -O3
STD ?= 20
BUILD ?= $(if $(filter 20,$(STD)),build,build/cxx$(STD))
CXXSTD := -std=c++$(STD) -pthread
WARN := -Wall -Wextra -Wpedantic
TARGET ?= -march=native
.PHONY: all help test examples bench diagnostics mutants format format-check dist
all: test examples

help:
	@printf '%s\n' \
	  'make              Run the tests and examples (C++20 and threads, STD=17 for C++17)' \
	  'make bench        Compare the working tree with the last commit in a minute' \
	  'make mutants      Break the headers at random and see if the tests notice' \
	  'make diagnostics  Check that invalid clients fail to compile, and why' \
	  'make format       Format C++ with clang-format-21 and Python with ruff' \
	  'make dist         Package the source and headers, check links and tables' \
	  'See tests/README.md and bench/README.md. Python tools need 3.11.' \
	  'Use a fresh BUILD directory when changing compiler, target or flags.'

COMPILE = $(CXX) $(CPPFLAGS) $(CXXSTD) $(CXXFLAGS) $(WARN) $(TARGET) -Iinclude
HEADERS := $(shell find include -name '*.hpp' 2>/dev/null)
TESTS := $(patsubst tests/%.cpp,$(BUILD)/test-%,$(wildcard tests/*.cpp))
TESTS += $(BUILD)/consumer-forward $(BUILD)/consumer-reverse
EXAMPLES := $(patsubst examples/%.cpp,$(BUILD)/example-%,$(wildcard examples/*.cpp))

test: $(TESTS)
	@set -e; for t in $^; do echo "Running $$t"; "$$t"; done

examples: $(EXAMPLES)
	@set -e; for t in $^; do "$$t"; done

$(BUILD)/test-%: tests/%.cpp tests/check.hpp examples/drivers.hpp $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BUILD)/example-%: examples/%.cpp examples/drivers.hpp $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) $< $(LDLIBS) -o $@

# Link the two translation units in both orders.
$(BUILD)/consumer-%.o: tests/consumer/%.cpp tests/consumer/index.hpp tests/check.hpp $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(COMPILE) -c $< -o $@
$(BUILD)/consumer-forward: $(BUILD)/consumer-build.o $(BUILD)/consumer-main.o
$(BUILD)/consumer-reverse: $(BUILD)/consumer-main.o $(BUILD)/consumer-build.o
$(BUILD)/consumer-forward $(BUILD)/consumer-reverse:
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(TARGET) $(LDFLAGS) $^ $(LDLIBS) -o $@

bench:
	python3 bench/bench.py --std "$(STD)"

mutants:
	python3 tests/mutate.py --std "$(STD)"

diagnostics:
	python3 tests/diagnostics.py --cxx "$(CXX)" --std "$(STD)"

SOURCES := $(HEADERS) $(wildcard tests/*pp tests/consumer/*pp examples/*pp bench/*pp)
format:
	clang-format-21 -i $(SOURCES)
	ruff format bench tests tools
format-check:
	clang-format-21 --dry-run --Werror $(SOURCES)
	ruff format --check bench tests tools
	ruff check bench tests tools

dist:
	python3 tools/package.py "$(BUILD)/dist"
