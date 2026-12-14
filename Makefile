CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -pthread
STD = -std=c++20

HEADERS = book.h rng.h stats.h sim.h

all: bench tests

bench: bench.cpp book.h rng.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ bench.cpp

tests: test.cpp sim.cpp $(HEADERS)
	$(CXX) $(STD) $(CXXFLAGS) -o $@ test.cpp sim.cpp

test: tests
	./tests

results: bench
	./bench > results/bench.md

clean:
	rm -rf bench tests

.PHONY: all test results clean
