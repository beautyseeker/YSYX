CXX ?= g++
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror

all: build/cachesim

build/cachesim: cachesim.cpp
	mkdir -p build
	$(CXX) $(CXXFLAGS) $< -o $@

test: build/cachesim
	python3 tests.py

# Requires an already built RV32 NEMU and PERF=1 SoC simulator.
integration: test
	python3 tests_soc.py

dse: build/cachesim
	python3 dse.py

clean:
	rm -rf build

.PHONY: all test integration dse clean
