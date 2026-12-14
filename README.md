# Markout

A limit order book and matching engine in C++20, and a market-making simulator that
trades on it.

## Running

    make            # bench and tests; needs a C++20 compiler, nothing else
    make test       # unit tests
    make results    # the benchmark, into results/bench.md

`./bench [messages] [replays] [seed]` takes its settings on the command line. The
defaults are what `make results` runs.

## The matching engine

[book.h](book.h) is price-time priority over a dense array of price levels. Each level
is a FIFO, a doubly linked list threaded through a pool of orders with a free list, so
the steady state never allocates. An order id is its pool slot plus a generation
counter. Cancel is O(1) with no hash map, and a stale id never cancels whoever reused
the slot. The next best price after a level empties comes from a two-level bitset: one
bit per price and one per 64 prices, so the search reads at most one summary word per
4,096 prices however sparse the book is.

From [results/bench.md](results/bench.md), on an Apple M5 Pro with clang 21 at -O2: a
synthetic stream of 4 million messages (52% limit orders, 43% cancels, 5% market orders)
with 4,210 orders resting on average.

| Messages | mean | p50 | p90 | p99 | p99.9 |
|---|---:|---:|---:|---:|---:|
| all | 8.9 ns | 8.3 ns | 14.9 ns | 28.0 ns | 47.5 ns |
| limit | 6.3 ns | 5.7 ns | 9.8 ns | 22.6 ns | 42.0 ns |
| cancel | 10.6 ns | 10.8 ns | 15.0 ns | 20.1 ns | 26.5 ns |
| market | 20.7 ns | 18.8 ns | 30.6 ns | 48.8 ns | 70.9 ns |

Throughput is 59.8 million messages a second, replay harness included. Repeat runs
move these by a few percent.

Timing a 10 ns operation needs care, since the clock on Apple Silicon ticks every 41.7 ns.
The replay is deterministic, so each message is timed in each of 32 replays and
averaged. A reading quantised to whole ticks is unbiased when the operation's phase
against the clock is random, so the average resolves well below one tick. Fences keep
the operation from overlapping the clock reads, and the measured cost of an empty timed
region (42 ns) is subtracted. Averaging also removes scheduler noise: single reads,
which keep it, have a p99.99 of 250 ns.

These are book operations alone: one thread, a book small enough to stay in cache, no
parsing and no network.

## Tests

[test.cpp](test.cpp) checks:

- the book against a slow `std::map` reference book on 200,000 random operations: every fill, best price and depth must match;
- the bitset's next-price search against brute force;
- the random number generator against splitmix64's reference output, and every sampler's mean and variance;
- the quoter's formulas by hand, and that its quotes never cross each other or the book, over 100,000 random states;
- that a day replays exactly from its seed, that two quoters on the same day see the same fair value, and that the markouts sum to the day's PnL.

## Layout

| File | What's there |
|---|---|
| `book.h` | order book, matching, the price bitset |
| `rng.h` | xoshiro256** and the samplers |
| `stats.h` | summaries and least squares through the normal equations |
| `sim.h`, `sim.cpp` | the market, the quoters, one simulated day |
| `bench.cpp` | the engine benchmark |
| `test.cpp` | the tests |
| `results/` | the output of `make results` |
