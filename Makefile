CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -pthread
STD = -std=c++20

HEADERS = book.h rng.h stats.h sim.h
STOCKS = AAPL MSFT INTC CSCO AMD QQQ AMZN SIRI

all: mm bench tests extract nasdaq

mm: mm.cpp sim.cpp $(HEADERS)
	$(CXX) $(STD) $(CXXFLAGS) -o $@ mm.cpp sim.cpp

bench: bench.cpp book.h rng.h timing.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ bench.cpp

tests: test.cpp sim.cpp $(HEADERS) itch.h feed.h micro.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ test.cpp sim.cpp

extract: extract.cpp itch.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ extract.cpp

nasdaq: nasdaq.cpp book.h itch.h feed.h micro.h stats.h timing.h sim.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ nasdaq.cpp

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

# nasdaq's feed for 30 july 2019 (3.66 GB), split into one file per stock
data: extract
	sh fetch.sh
	gzip -dc data/07302019.NASDAQ_ITCH50.gz | ./extract data $(STOCKS)

# the real day; needs make data
real: nasdaq
	./nasdaq -r 32 -t results/targets.txt $(STOCKS:%=data/%.itch) > results/nasdaq.md

# the engine benchmark and the simulated market: about a minute on 14 cores
results: mm bench
	./bench > results/bench.md
	./mm > results/mm.md

clean:
	rm -rf mm bench tests extract nasdaq out

.PHONY: all test check data real results clean
