CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -pthread
STD = -std=c++20

HEADERS = book.h rng.h stats.h sim.h

all: mm bench tests

mm: mm.cpp sim.cpp $(HEADERS)
	$(CXX) $(STD) $(CXXFLAGS) -o $@ mm.cpp sim.cpp

bench: bench.cpp book.h rng.h timing.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ bench.cpp

tests: test.cpp sim.cpp $(HEADERS)
	$(CXX) $(STD) $(CXXFLAGS) -o $@ test.cpp sim.cpp

test: tests
	./tests

# unit tests, then the thread count must not change a single number; ci runs this
check: tests mm
	./tests
	@mkdir -p out
	./mm 24 1 1 6 2>/dev/null > out/threads1.md
	./mm 24 3 1 6 2>/dev/null > out/threads3.md
	cmp out/threads1.md out/threads3.md
	@echo "same results at 1 and 3 threads"

# every number in the README: about a minute on 14 cores
results: mm bench
	./bench > results/bench.md
	./mm > results/mm.md

clean:
	rm -rf mm bench tests out

.PHONY: all test check results clean
