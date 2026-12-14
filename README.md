# Markout

A limit order book and matching engine in C++20, and a market-making simulator that
trades on it.

## Goal

A market maker earns the spread from traders who have no view and pays it back to
traders who know where the price is going. I wanted to measure both sides of that:
how much of the spread survives informed traders, what managing inventory is worth,
and whether reading the order flow helps.

Everything runs on my own order book, so fills depend on price, queue position and
who else is resting at the same price, not on a formula. Results come from 10,000
simulated trading days held out from the 500 days used for tuning.

## Running

    make            # every program; needs a C++20 compiler, nothing else
    make test       # unit tests
    make check      # unit tests, then checks the thread count changes no output
    make data       # downloads Nasdaq's sample day (3.7 GB) and splits out eight stocks
    make results    # every number below, into results/; about a minute on 14 cores

`./mm [days] [threads] [seed] [train_days]` and `./bench [messages] [replays] [seed]`
take their settings on the command line. The defaults are what `make results` runs.
The Nasdaq data isn't in the repo: `make data` fetches it from Nasdaq's public sample
files.

## The market

Prices are in ticks of $0.01 and sizes in lots of 100 shares, so a tick on a lot is $1.
A day is 23,400 one second steps (6.5 hours). Each step:

1. Fair value moves by a Gaussian step (σ = 0.5 ticks) plus, with probability
   0.001, a jump of ±8 ticks. Nobody in the book sees it directly.
2. Background makers know fair value as it was 5 seconds ago. They post about 1.5
   orders a side each second, a geometric distance back from it, pull any order that
   has crossed it, and otherwise cancel after about 30 seconds.
3. Informed traders (0.3 a second) see fair value now and take anything mispriced
   by more than a tick, up to 5 lots.
4. Noise traders (0.4 a second) send market orders of 1 + geometric lots, buy or
   sell at even odds.
5. The maker sees the book and the public trade tape, never fair value. It quotes
   one lot a side and requotes every second. An unchanged price keeps its place in the
   queue, quotes are post-only, and inventory is capped at 25 lots.

On held-out days the market everyone else makes has a mean spread of 1.67 ticks and
trades 22,807 lots a day. Its mid sits 0.99 ticks from fair value on average, and 18% of
volume is informed.

## The three quoters

Fixed quotes the mid ± h and ignores inventory until the cap. Of h = 0.5 to 3.0, h = 1.0
had the best Sharpe on training days.

Inventory is Avellaneda–Stoikov with a rolling horizon τ = 300 s in place of a
closing time. It quotes around a reservation price that leans against inventory q:

    r = mid − q·γσ²τ          half-spread = γσ²τ/2 + ln(1 + γ/k)/γ

σ² and k come from the training days. σ² = 0.311 ticks² per second, from one-minute
mid changes. k = 1.87 per tick comes from fitting λ(δ) = A·e^(−kδ) to the fill rates of
the fixed quoter at six distances (R² 0.993 on the log rates).

Flow is the same, but centred on the mid plus a forecast of the mid's next 10
seconds. The forecast is a least-squares fit on five things the maker can see: an
intercept, the queue imbalance at the touch, signed taker volume decayed fast and
slow, and the mid's change over the last 5 seconds.

γ for both came from a grid on training days, picking the best Sharpe: 0.007 for both.
The algebra behind every formula is in [DERIVATIONS.md](DERIVATIONS.md).

## Results

From [results/mm.md](results/mm.md), on 10,000 held-out days. Every quoter faces the
same days.

| Quoter | PnL/day | 95% CI | sd | fills/day | mean \|inventory\| |
|---|---:|---:|---:|---:|---:|
| Fixed, h = 1.0 | $287 | [264, 310] | $1,191 | 1,450 | 11.8 lots |
| Inventory, γ = 0.007 | $280 | [278, 281] | $65 | 1,699 | 0.4 lots |
| Flow, γ = 0.007 | $267 | [266, 268] | $58 | 1,683 | 0.3 lots |

### Inventory

Skewing quotes against inventory cut the sd of daily PnL 18× ($1,191 to $65) and mean
inventory from 11.8 lots to 0.4. Expected PnL didn't move: the paired difference is −$7 a day, 95% CI [−31, +16]. The fixed quoter
reaches its 25 lot cap almost every day, and fair value moves 86 ticks over a session
(sd), so its PnL is mostly a bet on direction.

### Adverse selection

A markout is s·(mid h seconds after the fill − fill price), with s = +1 when the maker
bought. At the moment of the fill the fixed quoter earns 0.73 ticks a lot against the mid. Sixty seconds
later 0.18 is left: 75% went to adverse selection. Informed traders took 21% of the lots
it traded and cost it $1.86 a lot, while noise traders paid it $0.76 a lot.

| Quoter | spread at fill | 10 s | 60 s | lost by 60 s |
|---|---:|---:|---:|---:|
| Fixed | 0.731 | 0.191 | 0.184 | 75% |
| Inventory | 0.596 | 0.157 | 0.165 | 72% |
| Flow | 0.509 | 0.149 | 0.159 | 69% |

### Order flow

The forecast explains 1.9% of 10-second mid moves out of sample (2.0% in sample).
Leaning on it cut the share lost to adverse selection from 72% to 69%, but the maker gave
up 15% of the spread it captured to get there. Net, it earned $12.5 a day less than
Inventory (95% CI [11.5, 13.4]). Its sd was 10% lower, so its Sharpe was higher, but that
came from holding less inventory, which a larger γ also buys. On training days Flow beat Inventory at every γ up to 0.005 and
lost above it. Sharpe picked 0.007, where it loses, and I kept that choice rather than
re-pick on held-out days.

### Paired days

Every quoter sees the same fair value path and arrivals, because each random process
draws from its own stream, seeded from the run's seed, the day and the process. That's common random numbers: paired
differences cancel the market noise two quoters share. Flow minus Inventory has an
interval 1.8× narrower than independent days would give. Against Fixed it doesn't help,
because Fixed's inventory swamps everything.

## The matching engine

[book.h](book.h) is price-time priority over a dense array of price levels. Each level
is a FIFO, a doubly linked list threaded through a pool of orders with a free list, so
the steady state never allocates. An order id is its pool slot plus a generation
counter. Cancel is O(1) with no hash map, and a stale id never cancels whoever reused
the slot. The next best price after a level empties comes from a three-level bitset: one
bit per price, one per 64 and one per 4,096, so finding it takes a few count-zeros
however sparse the book is. A ladder of 4 million prices has 16 words at the top.

From [results/bench.md](results/bench.md), on an Apple M5 Pro with clang 21 at -O2: a
synthetic stream of 4 million messages (52% limit orders, 43% cancels, 5% market orders)
with 4,210 orders resting on average.

| Messages | mean | p50 | p90 | p99 | p99.9 |
|---|---:|---:|---:|---:|---:|
| all | 9.2 ns | 8.3 ns | 14.9 ns | 28.0 ns | 46.0 ns |
| limit | 6.9 ns | 5.9 ns | 11.0 ns | 23.9 ns | 40.7 ns |
| cancel | 10.5 ns | 10.8 ns | 14.9 ns | 20.1 ns | 25.3 ns |
| market | 20.6 ns | 18.7 ns | 31.7 ns | 48.7 ns | 68.2 ns |

Throughput is 59.7 million messages a second, replay harness included. Repeat runs
move these by a few percent.

Timing a 10 ns operation needs care, since the clock on Apple Silicon ticks every 41.7 ns.
The replay is deterministic, so each message is timed in each of 32 replays and
averaged. A reading quantised to whole ticks is unbiased when the operation's phase
against the clock is random, so the average resolves well below one tick. Fences keep
the operation from overlapping the clock reads, and the measured cost of an empty timed
region (42 ns) is subtracted. A reading over 1 µs means the thread lost its core
mid-operation, and is left out of the average (0.0005% of readings). Single reads, which
keep that noise, have a p99.99 of 250 ns.

These are book operations alone: one thread, a book small enough to stay in cache, no
parsing and no network.

## Tests

[test.cpp](test.cpp) checks:

- the book against a slow `std::map` reference book on 200,000 random operations, including cancels of part of an order: every fill, best price, depth and front of queue must match;
- the bitset's next-price search against a `std::set` on ladders of up to 3 million prices, dense and sparse;
- the feed decoder's field offsets on hand-built messages, and that a message cut short stops it cleanly;
- the feed replay on a scripted day: executions in and out of turn, a replace losing its place, unknown orders, orders off the ladder, crosses and hidden trades, and that the recorded operations rebuild the same book;
- the random number generator against splitmix64's reference output, and every sampler's mean and variance;
- the quoter's formulas by hand, and that its quotes never cross each other or the book, over 100,000 random states;
- that a day replays exactly from its seed, that two quoters on the same day see the same fair value, and that the markouts sum to the day's PnL.

`make check` also runs the experiment at 1 and 3 threads and fails unless the output is
byte for byte the same. CI repeats it under AddressSanitizer with UBSan, and under
ThreadSanitizer.

## Limits

- No fees, rebates or latency race, and the maker trades one lot. That's why every Sharpe
  in results/mm.md is enormous; compare quoters to each other, not to real strategies.
- The market is a model with chosen parameters. I picked them so the spread, the mid's
  tracking error and the informed share looked plausible, not by fitting a real stock.
- The samplers use `log`, `cos` and `exp`, so another platform's maths library could
  change the last digits. On one machine every run is identical.
- The horizon τ stands in for Avellaneda–Stoikov's closing time. The exact stationary
  solution with inventory limits (Guéant, Lehalle and Fernandez-Tapia, 2013) would be
  the next step.

## Layout

| File | What's there |
|---|---|
| `book.h` | order book, matching, the price bitset |
| `itch.h` | the Nasdaq ITCH 5.0 decoder |
| `feed.h` | replays the feed through the book, and checks it |
| `rng.h` | xoshiro256** and the samplers |
| `stats.h` | summaries and least squares through the normal equations |
| `timing.h` | the clock, fences and per-operation timing |
| `sim.h`, `sim.cpp` | the market, the quoters, one simulated day |
| `mm.cpp` | calibration, the γ search, the held-out comparison |
| `bench.cpp` | the engine benchmark |
| `extract.cpp` | splits the day's feed by stock |
| `fetch.sh` | downloads the Nasdaq sample day |
| `test.cpp` | the tests |
| `results/` | the output of `make results` |
