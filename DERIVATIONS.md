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

The fixed quoter runs at six distances from the mid. Each second a quote is up counts as
one unit of exposure. Fills in a second are Poisson with mean λ(δ), so the maximum
likelihood estimate of λ at a distance is fills ÷ exposure. Then

    ln λ(δ) = ln A − kδ

is a straight line, fitted by least squares through the six (mean distance, ln rate)
points. The distance is measured to everyone else's mid when the quote goes up.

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
