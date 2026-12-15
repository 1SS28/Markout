# Markout

A limit order book and matching engine in C++20, checked against a day of Nasdaq's raw
order feed, and a market-making simulator that trades on it.

## Goal

A market maker earns the spread from traders who have no view and pays it back to
traders who know where the price is going. I wanted to measure both sides of that:
how much of the spread survives informed traders, what managing inventory is worth,
and whether reading the order flow helps.

Everything runs on my own order book, so fills depend on price, queue position and
who else is resting at the same price, not on a formula. Results come from 10,000
simulated trading days held out from the 500 days used for tuning. A day of Nasdaq data
checks the engine against real order flow, measures the same things on real stocks, and
gives the simulator a real stock to be fitted to.

## Running

    make            # every program; needs a C++20 compiler, nothing else
    make test       # unit tests
    make check      # unit tests, then checks the thread count changes no output
    make data       # downloads Nasdaq's sample day (3.7 GB) and splits out eight stocks
    make real       # the Nasdaq results and the fit to Microsoft, into results/
    make results    # the benchmark and both simulated markets, into results/

`./mm [days] [threads] [seed] [train_days] [market.params]`, `./bench [messages]
[replays] [seed]`, `./nasdaq [-r replays] [-t targets.txt] files...` and `./fit
<targets.txt> <stock> [days] [threads] [out.params]` take their settings on the command
line. The defaults are what the make targets run. The Nasdaq data isn't in the repo:
`make data` fetches it from Nasdaq's public sample files.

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

A second group of background makers, posting 1 to 8 ticks further back, is off here. The
market fitted to Microsoft below needs it.

On held-out days the market everyone else makes has a mean spread of 1.67 ticks and
trades 22,807 lots a day. Its mid sits 0.99 ticks from fair value on average, and 18% of
volume is informed.

## The four quoters

Fixed quotes the mid ± h and ignores inventory until the cap. Of h = 0.5 to 8.0, h = 1.0
had the best Sharpe on training days.

Inventory is Avellaneda–Stoikov with a rolling horizon τ = 300 s in place of a
closing time. It quotes around a reservation price that leans against inventory q:

    r = mid − q·γσ²τ          half-spread = γσ²τ/2 + ln(1 + γ/k)/γ

σ² and k come from the training days. σ² = 0.311 ticks² per second, from one-minute
mid changes. k = 1.87 per tick comes from fitting λ(δ) = A·e^(−kδ) to the fill rates of
the fixed quoter at the six distances out to 3 ticks (R² 0.993 on the log rates). Further
out, fills come almost only from jumps and the exponential stops fitting.

Flow is the same, but centred on the mid plus a forecast of the mid's next 10
seconds. The forecast is a least-squares fit on five things the maker can see: an
intercept, the queue imbalance at the touch, signed taker volume decayed fast and
slow, and the mid's change over the last 5 seconds.

Micro is the same again, centred on the micro-price: where the mid is expected to go
given the queue imbalance and the spread, from a Markov chain fitted to the touch's
step-to-step transitions on the training days. It's the same estimator as on the Nasdaq
day below.

Each picks its own γ from a grid of 0.001 to 0.2 on training days, by Sharpe: 0.007 for
Inventory and Micro, 0.005 for Flow. The held-out days also run Flow at Inventory's γ, so
one comparison is the whole strategy and the other is only where the quotes are centred.
The algebra behind every formula is in [DERIVATIONS.md](DERIVATIONS.md).

## Results

From [results/mm.md](results/mm.md), on 10,000 held-out days. Every quoter faces the
same days.

| Quoter | PnL/day | 95% CI | sd | fills/day | mean \|inventory\| |
|---|---:|---:|---:|---:|---:|
| Fixed, h = 1.0 | $287 | [264, 310] | $1,191 | 1,450 | 11.8 lots |
| Inventory, γ = 0.007 | $280 | [278, 281] | $65 | 1,699 | 0.4 lots |
| Flow, γ = 0.005 | $294 | [293, 295] | $64 | 1,827 | 0.4 lots |
| Micro, γ = 0.007 | $270 | [269, 272] | $67 | 1,735 | 0.4 lots |
| Flow at Inventory's γ = 0.007 | $270 | [269, 271] | $58 | 1,675 | 0.3 lots |

### Inventory

Skewing quotes against inventory cut the sd of daily PnL 18× ($1,191 to $65) and mean
inventory from 11.8 lots to 0.4. Expected PnL didn't move: the paired difference is −$7 a
day, 95% CI [−31, +16]. The fixed quoter reaches its 25 lot cap almost every day, and
fair value moves 86 ticks over a session (sd), so its PnL is mostly a bet on direction.

### Adverse selection

A markout is s·(mid h seconds after the fill − fill price), with s = +1 when the maker
bought. At the moment of the fill the fixed quoter earns 0.73 ticks a lot against the
mid. Sixty seconds later 0.18 is left: 75% went to adverse selection. Informed traders
took 21% of the lots it traded and cost it $1.86 a lot, while noise traders paid it $0.76
a lot.

| Quoter | spread at fill | 10 s | 60 s | lost by 60 s |
|---|---:|---:|---:|---:|
| Fixed | 0.731 | 0.191 | 0.184 | 75% |
| Inventory | 0.596 | 0.157 | 0.165 | 72% |
| Flow | 0.518 | 0.152 | 0.161 | 69% |
| Micro | 0.592 | 0.147 | 0.156 | 74% |

### Order flow

The forecast explains 1.9% of 10-second mid moves out of sample. Its value shows up in
γ. At Inventory's γ, centring on the forecast cuts the share lost to adverse selection
from 72% to 69%, but gives up 14% of the spread captured to get there, and earns $9.7 a
day less (95% CI [8.8, 10.6]). Left to pick its own γ on training days, Flow takes 0.005
and quotes tighter: it trades 8% more, still loses only 69%, and earns $14.3 a day more
than Inventory (95% CI [13.4, 15.3]) with the same sd.

### The micro-price

At a one-tick spread the fitted micro-price leans up to a quarter of a tick toward the
thin side of the book, but out of sample it says nothing about the mid 10 seconds later
(R² −0.002). Centring on it costs $9.3 a day against Inventory at the same γ (95% CI
[9.0, 9.6]). On the training days the mid does tick toward the thin side first, which is
where that quarter tick comes from, but here the move doesn't last.

### Paired days

Every quoter sees the same fair value path and arrivals, because each random process
draws from its own stream, seeded from the run's seed, the day and the process. That's
common random numbers: paired differences cancel the market noise two quoters share.
Micro minus Inventory has an interval 5.7× narrower than independent days would give, and
Flow minus Inventory at the same γ 1.8×. Against Fixed it doesn't help, because Fixed's
inventory swamps everything.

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
parsing and no network. The next section runs the same engine on real order flow.

## A day of Nasdaq

Nasdaq publishes sample days of TotalView-ITCH 5.0, its raw order feed: every order added,
cancelled, replaced or executed in every stock, stamped to the nanosecond. 30 July 2019 is
282 million messages. `make data` downloads it, and [extract.cpp](extract.cpp) splits out
eight stocks in 17 seconds: six whose spread is one tick most of the time (MSFT, INTC,
CSCO, AMD, QQQ and SIRI), AAPL at one tick about half the time, and AMZN, whose spread
averages 39 ticks. Everything below is in [results/nasdaq.md](results/nasdaq.md), and covers
9:30 to 16:00 unless it says otherwise.

### Rebuilding the book

Every add, cancel, replace and execution goes through the engine, 7.3 million messages from
4:00 to 20:00 across the eight stocks. Not one referred to an order the book didn't hold,
and no new order was priced through the other side of the book.

Nasdaq names the resting order each execution hit, which makes a strict test of
price-time priority. In 201,859 of 202,964 executions (99.46%) it was the order the engine
had first in line at the best price, so the engine's own matching filled it. The other
1,105, mostly in AMZN and AAPL, were also at the best price, but a few lots back in the
queue. The feed doesn't say why Nasdaq filled those out of turn.

### The engine on real order flow

| | mean | p50 | p99 | p99.9 |
|---|---:|---:|---:|---:|
| add | 11.8 ns | 11.7 ns | 26.2 ns | 45.5 ns |
| cancel | 12.7 ns | 11.9 ns | 28.8 ns | 49.5 ns |
| partial cancel | 16.1 ns | 15.8 ns | 31.5 ns | 39.1 ns |
| execution | 22.0 ns | 22.2 ns | 39.0 ns | 45.6 ns |
| replace | 23.0 ns | 23.3 ns | 41.6 ns | 49.5 ns |

That's 7.2 million book operations, timed the same way as the synthetic benchmark above.
End to end, decoding each message, finding its order in a hash map and updating the book,
runs at 20 to 29 million messages a second depending on the stock.

The real feed found a slow path the synthetic one never hit. At 4 a.m. Cisco's book held
two to four orders, on a ladder of 4.2 million prices, the largest the program builds,
because one order was priced at $199,999.99. When the best order left, finding the next price meant scanning 1,024 summary
words, about 450 ns. A third level in the price bitset, one bit per 4,096 prices, cuts the
worst case to 16 words, and Cisco's p99.9 fell from 381 ns to 40 ns.

### Adverse selection

For every displayed order that was hit, s·(mid h seconds later − fill price), per lot,
with s = +1 when it was a bid. The edge is against the mid just before the fill.

| Stock | edge | 1 s | 10 s | 60 s | lost by 60 s |
|---|---:|---:|---:|---:|---:|
| MSFT | 0.562 | −0.480 | −0.753 | −0.532 | 195% |
| INTC | 0.504 | −0.318 | −0.338 | −0.389 | 177% |
| AMD | 0.501 | −0.315 | −0.396 | −0.379 | 176% |
| QQQ | 0.516 | −0.257 | −0.243 | −0.337 | 165% |
| AAPL | 0.706 | −0.498 | −0.450 | −0.226 | 132% |
| SIRI | 0.500 | −0.236 | −0.170 | −0.156 | 131% |
| CSCO | 0.544 | −0.262 | −0.176 | −0.051 | 109% |

On every stock, resting orders that got filled gave back more than their whole edge
within a second. A one-tick stock's resting order earns half a tick when it's hit, and ten
seconds later it's down 0.17 to 0.75 ticks. That's before Nasdaq's rebate for adding
liquidity, roughly 0.2 to 0.3 cents a share, which the feed doesn't show. So quoting at
the touch can only pay through something this table leaves out: the rebate, a place near
the front of the queue, or knowing when to step away. This is the market the simulator
is fitted to below.

### Queue imbalance and the micro-price

I = bid size ÷ (bid size + ask size) at the touch, sampled at every change of the touch.
How often the mid's next move was up:

| Stock | I < 0.1 | 0.2–0.3 | 0.4–0.5 | 0.5–0.6 | 0.7–0.8 | ≥ 0.9 | "up when I > ½" right |
|---|---:|---:|---:|---:|---:|---:|---:|
| MSFT | 18% | 30% | 44% | 52% | 68% | 84% | 66.7% |
| INTC | 14% | 35% | 47% | 53% | 66% | 86% | 64.7% |
| QQQ | 14% | 30% | 45% | 51% | 69% | 85% | 68.1% |
| AAPL | 30% | 39% | 47% | 55% | 64% | 74% | 61.4% |
| AMZN | 40% | 44% | 54% | 49% | 54% | 59% | 55.6% |

The imbalance is a strong one-move forecast on the one-tick stocks and a weak one on AMZN,
where the spread averages 39 ticks and the queues at the touch hold under a lot.

Stoikov's micro-price (2018) turns it into a price. It treats (I in tenths, spread) as a
Markov chain and asks where the mid ends up once the imbalance has played out, which
[DERIVATIONS.md](DERIVATIONS.md) works through. It's fitted on each stock's morning and
scored on its afternoon. R² is against the plain mid, so 0 is no better than the mid:

| Stock | next move: weighted mid | micro-price | 1 s: weighted | micro-price | 60 s: weighted | micro-price |
|---|---:|---:|---:|---:|---:|---:|
| MSFT | 0.138 | 0.159 | 0.094 | 0.087 | 0.005 | 0.004 |
| INTC | 0.093 | 0.124 | 0.131 | 0.134 | 0.009 | 0.011 |
| CSCO | 0.175 | 0.161 | 0.243 | 0.222 | 0.051 | 0.035 |
| AMD | 0.144 | 0.147 | 0.177 | 0.163 | 0.029 | 0.019 |
| QQQ | 0.173 | 0.204 | 0.098 | 0.103 | 0.005 | 0.005 |
| AAPL | −0.133 | 0.034 | 0.009 | 0.019 | −0.002 | −0.001 |
| SIRI | 0.420 | 0.342 | 0.105 | 0.202 | 0.252 | 0.233 |

The weighted mid, mid + spread·(I − ½), overshoots. On AAPL, where the spread is often two
ticks, it's worse than the plain mid (R² −0.133) and the micro-price fixes that. For the
next move, the micro-price beats the weighted mid on five of seven stocks and loses on CSCO
and SIRI. Except on SIRI, whose queues are 667 lots deep and whose mid
barely moves, neither says much about the mid a minute out: the imbalance is about the next
tick, not the next minute.

## The market fitted to Microsoft

The hand-built market's parameters are guesses. [fit.cpp](fit.cpp) fits seven of them to
Microsoft's day by simulated moments: it searches for the parameters whose simulated
days, with no maker in them, best match seven statistics measured on the feed
([results/fit-msft.md](results/fit-msft.md)).

| Statistic | MSFT | fitted |
|---|---:|---:|
| mean spread | 1.24 ticks | 1.57 ticks |
| depth at the touch, a side | 6.0 lots | 8.0 lots |
| depth 1 to 5 ticks behind the touch, a side | 59.6 lots | 52.8 lots |
| mid variance per second | 0.532 ticks² | 0.529 ticks² |
| taker orders a second | 0.66 | 0.65 |
| lots per taker order | 1.71 | 1.71 |
| edge lost by 60 s | 195% | 189% |

Five of the seven land within 12%. The spread and the depth at the touch don't: one rate
refills the touch, so a faster rate narrows the spread and deepens the touch together, and
the fit settles between them.

The first version fitted six statistics, without the depth behind the touch, and left the
book empty there. When a taker cleared the touch, the next price could be a quoter 8 ticks
out, which made $1,900 a day catching those orders. Fitting the depth behind the touch
removed it.

On 10,000 held-out days of the fitted market ([results/mm-msft.md](results/mm-msft.md)),
54% of the volume is informed:

| Quoter | PnL/day | 95% CI | sd | fills/day |
|---|---:|---:|---:|---:|
| Fixed, h = 8.0 | −$4 | [−7, −2] | $138 | 3 |
| Inventory, γ = 0.2 | $0 | [0, 0] | $1 | 0 |
| Micro, γ = 0.2 | $0 | [0, 0] | $1 | 0 |
| Flow, γ = 0.007 | $464 | [463, 466] | $63 | 2,006 |

Without a forecast nothing makes money. Every fixed spread from 0.5 to 8 ticks lost on
the training days, and so did Inventory and Micro at every γ until they quote so wide they
never trade. Flow earns 0.27 ticks a lot against the mid at the fill and still has 86% of
it a minute later.

That result says more about the model than about Microsoft. Flow's regression explains
15.4% of 10-second mid moves in the fitted market, out of sample. The same regression, on
the same five inputs, explains 1.7% of them on Microsoft's afternoon
([results/nasdaq.md](results/nasdaq.md)). The fitted market is about nine times as
predictable from its order flow as Microsoft was, and none of the seven statistics
measure that. Fitting that R² as an eighth would be the next step. The micro-price doesn't
help here either (R² 0.001).

## Tests

[test.cpp](test.cpp) checks:

- the book against a slow `std::map` reference book on 200,000 random operations, including cancels of part of an order: every fill, best price, depth and front of queue must match;
- the bitset's next-price search against a `std::set` on ladders of up to 3 million prices, dense and sparse;
- the feed decoder's field offsets on hand-built messages, and that a message cut short stops it cleanly;
- the feed replay on a scripted day: executions in and out of turn, a replace losing its place, unknown orders, orders off the ladder, crosses and hidden trades, and that the recorded operations rebuild the same book;
- the micro-price against a two-state chain solved by hand, and that merging two halves gives the same answer;
- the random number generator against splitmix64's reference output, and every sampler's mean and variance;
- the quoter's formulas by hand, and that its quotes never cross each other or the book, over 100,000 random states;
- that a day replays exactly from its seed, that two quoters on the same day see the same fair value, that the markouts sum to the day's PnL, that the deep group of background orders fills in behind the touch without moving the fair value path, and that a parameter file reads back as written.

`make check` also runs the experiment at 1 and 3 threads and fails unless the output is
byte for byte the same. CI repeats it under AddressSanitizer with UBSan, and under
ThreadSanitizer.

## Limits

- No fees, rebates or latency race, and the maker trades one lot. That's why every Sharpe
  in results/ is enormous; compare quoters to each other, not to real strategies.
- The first market's parameters were picked by hand so the spread, the mid's tracking
  error and the informed share looked plausible. The second is fitted to one stock on one
  day, by seven statistics. Its spread and touch are 27% and 34% wider and deeper than
  Microsoft's, and it is about nine times as predictable from order flow, which none of the
  seven measure.
- The Nasdaq results are one day. The micro-price is fitted on that day's morning and
  scored on its afternoon, which is out of sample but not a different day.
- Markouts on the Nasdaq day cover displayed orders only, and leave out the rebate for
  adding liquidity, which isn't in the feed.
- 0.54% of executions on the Nasdaq day hit an order a few lots back in the queue rather
  than the one at its front. The feed doesn't say why, so the book treats them as
  executions of the order named.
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
| `micro.h` | the micro-price |
| `rng.h` | xoshiro256** and the samplers |
| `stats.h` | summaries and least squares through the normal equations |
| `timing.h` | the clock, fences and per-operation timing |
| `sim.h`, `sim.cpp` | the market, the quoters, one simulated day |
| `mm.cpp` | calibration, the γ search, the held-out comparison |
| `bench.cpp` | the engine benchmark |
| `extract.cpp` | splits the day's feed by stock |
| `nasdaq.cpp` | the engine and the market statistics on the Nasdaq day |
| `fit.cpp` | fits the simulated market to a real stock |
| `fetch.sh` | downloads the Nasdaq sample day |
| `test.cpp` | the tests |
| `results/` | the output of `make real` and `make results` |
