CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -pthread
STD = -std=c++20

all: bench tests

bench: bench.cpp book.h rng.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ bench.cpp

tests: test.cpp book.h rng.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ test.cpp

test: tests
	./tests

results: bench
	./bench > results/bench.md

clean:
	rm -rf bench tests

.PHONY: all test results clean
