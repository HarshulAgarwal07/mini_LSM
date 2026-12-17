CXX         := clang++
CXXFLAGS    := -std=c++17 -Wall -Wextra
BREW_PREFIX := /opt/homebrew

CPPFLAGS    := -Iinclude -I$(BREW_PREFIX)/include
LDFLAGS     := -L$(BREW_PREFIX)/lib -Wl,-rpath,$(BREW_PREFIX)/lib
LDLIBS      := -lcrc32c

DEBUG_FLAGS := -g -O1 -fsanitize=address,undefined
BENCH_FLAGS := -O3 -DNDEBUG

TEST_SRC    := tests/integrity_test.cpp
BENCH_SRC   := benchmarks/engine_bench.cpp
HEADERS     := $(wildcard include/minilsm/*.h)

.PHONY: all test bench-run clean

all: mini_lsm bench

mini_lsm: $(TEST_SRC) $(HEADERS)
	$(CXX) $(CXXFLAGS) $(DEBUG_FLAGS) $(CPPFLAGS) $(TEST_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

bench: $(BENCH_SRC) $(HEADERS)
	$(CXX) $(CXXFLAGS) $(BENCH_FLAGS) $(CPPFLAGS) $(BENCH_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

test: mini_lsm
	cd "$$(mktemp -d)" && "$(CURDIR)/mini_lsm"

bench-run: bench
	cd "$$(mktemp -d)" && "$(CURDIR)/bench"

clean:
	rm -f mini_lsm bench