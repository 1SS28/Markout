# Markout

A limit order book and matching engine in C++20.

## Running

    make test       # builds and runs the tests; needs a C++20 compiler, nothing else

## The matching engine

[book.h](book.h) is price-time priority over a dense array of price levels. Each level
is a FIFO, a doubly linked list threaded through a pool of orders with a free list, so
the steady state never allocates. An order id is its pool slot plus a generation
counter. Cancel is O(1) with no hash map, and a stale id never cancels whoever reused
the slot. The next best price after a level empties comes from a two-level bitset: one
bit per price and one per 64 prices, so the search reads at most one summary word per
4,096 prices however sparse the book is.

## Tests

[test.cpp](test.cpp) checks:

- the book against a slow `std::map` reference book on 200,000 random operations: every fill, best price and depth must match;
- the bitset's next-price search against brute force;
- the random number generator against splitmix64's reference output, and every sampler's mean and variance.

## Layout

| File | What's there |
|---|---|
| `book.h` | order book, matching, the price bitset |
| `rng.h` | xoshiro256** and the samplers |
| `test.cpp` | the tests |
