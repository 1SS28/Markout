# Derivations

Where each formula in the code comes from. Prices are in ticks, sizes in lots, time in
seconds.

## Avellaneda–Stoikov quotes

`Quoter::quote` in [sim.h](sim.h).

The setup from Avellaneda and Stoikov (2008): the mid follows S_t = s + σW_t. The maker
holds cash x and inventory q, and quotes a bid at s − δᵇ and an ask at s + δᵃ. Market
orders hit a quote δ away from the mid at Poisson rate λ(δ) = A·e^(−kδ). The maker
maximises expected exponential utility of its wealth at time T, E[−exp(−γ(x + q·S_T))],
where γ is its risk aversion.

### Step 1: the reservation price

If the maker stops trading, its value is

    v(x, s, q, t) = E[−exp(−γ(x + q·S_T))] = −exp(−γx) · exp(−γqs) · exp(γ²q²σ²(T−t)/2)

using E[e^(aZ)] = e^(a²/2) for a standard normal Z.

The reservation bid r is the price at which buying one more lot leaves it indifferent:
v(x − r, s, q + 1, t) = v(x, s, q, t). Taking logs,

    γr − γs + γ²σ²(T−t)·((q+1)² − q²)/2 = 0   ⇒   rᵇ = s − (2q + 1)·γσ²(T−t)/2

and the same for selling one lot gives rᵃ = s + (1 − 2q)·γσ²(T−t)/2. Their midpoint is

    r = s − q·γσ²(T−t)

A long maker values the stock below the mid, and more so the more it holds and the longer
it must hold it. That's the skew.

### Step 2: how far from the reservation price to quote

With fills, the value function u solves the HJB equation

    u_t + ½σ²u_ss + max_δᵇ λ(δᵇ)[u(x − s + δᵇ, q + 1) − u] + max_δᵃ λ(δᵃ)[u(x + s + δᵃ, q − 1) − u] = 0

Try u = −exp(−γx)·exp(−γθ(s, q, t)). The bid term becomes u·λ(δ)·(e^(−γD) − 1), where
D = δ − (s − rᵇ) is how far below its reservation bid the maker buys. Since u < 0,
maximising the term means minimising A·e^(−kδ)·(e^(−γD) − 1) over δ. Setting the
derivative to zero:

    −k(e^(−γD) − 1) − γe^(−γD) = 0   ⇒   e^(−γD) = k/(k + γ)   ⇒   D = ln(1 + γ/k)/γ

So the maker quotes a margin of ln(1 + γ/k)/γ beyond each reservation price. As γ → 0 this
tends to 1/k, which is what a risk-neutral maker gets by maximising its expected profit
per unit time, D·A·e^(−kD). Putting both sides together, around r:

    half-spread = γσ²(T−t)/2 + ln(1 + γ/k)/γ

Using the frozen-quote θ from step 1 inside step 2 is Avellaneda and Stoikov's own
approximation. It holds when inventory stays small, which it does here (0.4 lots on
average).

### What the code changes

There is no closing time. The code puts a fixed τ = 300 s in place of T − t, so the maker
always prices its inventory as if it had five minutes left to hold it. The quotes then
round outward to whole ticks (bid down, ask up), are clamped so they never cross the rest
of the book, and switch off on the side that would push inventory past 25 lots.

Units: γ is per dollar (per tick-lot), σ² is ticks² per second, so γσ²τ is ticks per lot
of inventory. At the chosen γ = 0.007 the skew is 0.007 × 0.311 × 300 ≈ 0.65 ticks per
lot, and the half-spread is 0.33 + 0.53 ≈ 0.86 ticks.

## Fill intensity, A and k

`mm.cpp`, the calibration loop.

The fixed quoter runs at ten distances from the mid, and the fit uses the six out to 3 ticks. Each second a quote is up counts as
one unit of exposure. Fills in a second are Poisson with mean λ(δ), so the maximum
likelihood estimate of λ at a distance is fills ÷ exposure. Then

    ln λ(δ) = ln A − kδ

is a straight line, fitted by least squares through the six (mean distance, ln rate)
points. Further out, fills come almost only from jumps, and the line bends. The distance is measured to everyone else's mid when the quote goes up.

## σ²

Over one second the mid bounces between bid and ask, which inflates its variance and
then mean-reverts. Over a minute that noise is small next to the drift of fair value, so
the code uses the variance of 60-second mid changes divided by 60. The fair value
process has σ² = 0.5² + 0.001 × 8² = 0.314 per second, and the estimate is 0.311.

## Markouts add up to PnL

`run_day` in [sim.cpp](sim.cpp), checked in `test_sim`.

Let fill i have side sᵢ (+1 when the maker bought), size qᵢ and price pᵢ, and let m_t
be the mid. Starting flat, cash at the close is −Σ sᵢqᵢpᵢ and inventory is Σ sᵢqᵢ, so
marking at the closing mid m_T,

    PnL = Σ sᵢqᵢ(m_T − pᵢ)

That is the sum of the closing markouts. Each one splits as

    s(m_T − p) = s(m_fill − p) + s(m_{fill+h} − m_fill) + s(m_T − m_{fill+h})

The first term is spread earned, the second is adverse selection over h seconds (negative
when the price moves against the fill), and the third is the drift of inventory after that.
"Lost by 60 s" in the README is −(second term at h = 60) ÷ (first term).

## The fair value regression

`Ols` in [stats.h](stats.h).

Least squares through the normal equations, XᵀXβ = Xᵀy, solved by Gaussian elimination
with partial pivoting. With five columns and 70 million rows that's fine; QR would only
matter if XᵀX were badly conditioned. The class keeps XᵀX, Xᵀy and yᵀy, so R² needs no
second pass:

    SSE = yᵀy − 2βᵀXᵀy + βᵀXᵀXβ      SST = yᵀy − n·ȳ²      R² = 1 − SSE/SST

Out-of-sample R² takes the β fitted on training days and these sums from held-out days.

## Common random numbers

Each random process draws from its own stream, seeded from (seed, day, process).
Each step draws the same count from each stream whatever the book looks like: informed
traders draw their arrivals even when nothing is mispriced. So two quoters on the same day
see the same fair value path and the same arrival times and sizes. Their daily PnLs are
then positively correlated, and

    Var(X − Y) = Var X + Var Y − 2·Cov(X, Y)

is smaller than it would be from independent days. The "CI narrower by" column in
results/mm.md is √(Var X + Var Y) ÷ sd(X − Y).

## The micro-price

`MicroPrice` in [micro.h](micro.h), from Stoikov, "The micro-price: a high-frequency
estimator of future prices" (Quantitative Finance, 2018).

The state is x = (I, S): the queue imbalance I = Q_bid / (Q_bid + Q_ask) at the touch,
cut into tenths, and the spread S in ticks. The micro-price is the mid the book is
expected to reach once the current imbalance has played out:

    P_micro = lim_{i→∞} E[M_{τᵢ} | X_t = x]

where τᵢ is the time of the i-th change of the mid after t. Write it as the mid plus
G(x) = g¹(x) + g²(x) + ..., where gⁱ is the expected size of the i-th move.

### The first move

From x, one step either leaves the mid alone and moves the state to y, with probability
Q(x, y), or moves the mid by some k, with expected move r(x) = Σ_k k·P(move k | x).
Conditioning on that step,

    g¹ = r + Q·g¹   ⇒   g¹ = (1 − Q)⁻¹ r

The code counts transitions between consecutive samples: Q(x, y) is the share of steps
from x that land in y with no move, and r(x) is the sum of the moves from x over the steps
from x.

### The moves after it

Let T(x, y) be the probability that a step from x moves the mid and lands in y. Then
B = (1 − Q)⁻¹T is the distribution of the state just after the first move, given where
the chain started, and by the Markov property

    gⁱ⁺¹ = B·gⁱ   so   G = g¹ + B·g¹ + B²·g¹ + ...

### Why the sum converges

Every observation is added twice: as seen, and mirrored, with I → 1 − I and the move
negated. That makes g¹ odd under the mirror and B even, so the chain has no drift: B
mixes toward a distribution that is symmetric under the mirror, against which g¹
averages to zero, and Bⁱ·g¹ → 0. The code stops at six terms. On the Nasdaq data the
sixth term is at most 0.0003 ticks, and six terms differ from 200 by under 0.0001.

### Against the weighted mid

The weighted mid is (Q_bid·P_ask + Q_ask·P_bid) / (Q_bid + Q_ask) = mid + S·(I − ½). It
says a nearly empty ask means the price is about to be the ask. For MSFT, INTC, CSCO, AMD
and QQQ, the micro-price at the extreme tenths of I is 17–33% closer to the mid than that,
because the next move goes the way I points less often than I suggests (84% up for MSFT
when I ≥ 0.9, not 95%), and some moves come back. For AAPL and SIRI the two nearly agree.

### Out-of-sample R²

    R² = 1 − Σ(y − f)² / Σy²

where y is the mid's realised change and f the forecast. The denominator is the error of
forecasting no change, so 0 means no better than the plain mid and a negative value means
worse. With a mean change near zero this is the usual R² to within rounding.

## Markouts on the real feed

`nasdaq.cpp`.

The same identity as in the simulator, from the side of whoever was resting: for every
displayed order hit, s·(m_{t+h} − p) per share, s = +1 if it was a bid. A cent on 100
shares is $1, so per share in ticks is dollars per lot, the simulator's unit. The edge is
s·(m_before − p): half the spread when the touch is one tick wide. m_{t+h} is the mid as
of the first point of a 100 ms grid at or after t + h. "Lost by 60 s" is
(edge − markout at 60 s) ÷ edge, so above 100% means the price moved against the order by
more than the edge it was filled with. Exchange rebates, about 0.2–0.3 cents a share for
adding liquidity on Nasdaq, aren't in the data and aren't added.

## Fitting the simulator to a real day

`fit.cpp`.

The method of simulated moments: pick parameters θ to minimise

    L(θ) = Σⱼ (ln mⱼ(θ) − ln m̂ⱼ)²

over seven statistics mⱼ, each the average over 60 simulated days with no maker, against
the same statistic m̂ⱼ measured on the real day. Logs make each statistic count the same
whatever its scale. The 60 days use the same seeds for every θ (common random numbers
again), so L is a deterministic function of θ and the search never accepts a move because
of luck.

Each statistic is mostly set by one parameter, which is what lets seven be fitted to seven:

| Statistic | mostly set by |
|---|---|
| mid variance per second | σ, the fair value's step |
| spread | bg_offset, how far back background makers post |
| depth at the touch | bg_rate, how often they post |
| taker orders a second | noise_rate |
| lots per taker order | noise_size |
| edge lost by 60 s | inf_rate, the informed traders' arrival rate |
| depth 1 to 5 ticks behind the touch | bg_deep, the rate of a second group of background orders posted 1 to 8 ticks further back |

The search moves one parameter at a time by a factor, keeps any move that lowers L, and
shrinks the factor (to its square root) once a full pass over the seven finds nothing. A
probability p moves through its odds, p/(1 − p) times the factor, so it stays inside (0, 1).

The search is local, so it runs from two starts: the hand-built market, and a tight book
that posts 90% of its orders at the innermost price with the deep group behind it. The
tight book ends lower, 0.158 against 0.239. Two of its parameters reach their bounds.
bg_offset reaches 0.9999, so the first group posts only at the innermost price and the deep
group supplies all the depth behind it. noise_size reaches 1, so every noise order is one
lot and the larger real orders have to come from informed traders.

The spread still ends at 1.57 ticks against Microsoft's 1.24, and the touch at 8.0 lots
against 6.0. One rate, bg_rate, refills the touch, so a faster rate narrows the spread and
deepens the touch together, and the fit settles between them. A model that matched both
would need the touch refilled by orders that don't stay, like a maker who joins the best
price only when it's empty.

## Timing below the clock's resolution

`bench.cpp`.

Say the clock ticks every Δ (41.7 ns here) and an operation takes d < Δ. If its start
falls at a uniformly random point between ticks, the reading is Δ with probability d/Δ
and 0 otherwise, so its expected value is exactly d. The same holds for d > Δ, with
readings of ⌊d/Δ⌋Δ and ⌈d/Δ⌉Δ. Each reading is off by at most Δ, so its sd is at most
Δ/2, and the mean of 32 replays has an sd of at most 41.7/(2√32) ≈ 3.7 ns. That spreads
the percentiles a little but leaves the mean unbiased.

Now and then the thread loses its core in the middle of a timed operation, to an
interrupt or the scheduler, and the reading is 0.1 to 1.5 ms. Averaged over 32 replays,
one of those still adds several µs, enough to own the p99.9. No book operation on these
data takes a microsecond, so a reading over 1 µs is left out of its operation's average
(all of them are kept only if every reading is over). That drops under 0.001% of
readings, and the results files say how many.

## Sharpe

Daily mean PnL ÷ daily sd × √252, for 252 trading days a year.
