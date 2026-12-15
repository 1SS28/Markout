// a simulated market for one stock and a market maker quoting in it
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "book.h"
#include "micro.h"
#include "stats.h"

// prices in ticks ($0.01) and sizes in lots (100 shares), so a tick on a lot is $1
struct Params {
    int steps = 23400;    // a 6.5 hour session of one second steps
    int warmup = 600;     // unscored steps that build the book before the session
    int32_t ticks = 1 << 15;
    double start = 10000;  // $100.00

    // fair value: gaussian steps plus rare symmetric jumps
    double sigma = 0.5;
    double jump_p = 0.001;
    double jump = 8;

    // background makers know the fair value as it was bg_lag steps ago: they quote around
    // it, a random distance back, and pull anything that has crossed it
    int bg_lag = 5;
    double bg_rate = 1.5;     // new orders per side per step
    double bg_offset = 0.35;  // geometric parameter for the distance back
    double bg_life = 30;      // mean steps an order rests before it is cancelled
    int bg_max = 3;           // size uniform on 1..bg_max
    // a second group posts further back, uniform on 1..bg_deep_ticks behind the first; off in the
    // hand-built market, and what keeps a fitted book from emptying behind its touch
    double bg_deep = 0;       // new orders per side per step
    int bg_deep_ticks = 8;

    // noise takers: market orders, either side with equal odds
    double noise_rate = 0.4;
    double noise_size = 0.5;  // size is 1 + geometric

    // informed takers see fair value and take anything mispriced by more than edge
    double inf_rate = 0.3;
    double inf_edge = 1.0;
    int inf_size = 5;

    // the maker
    int mm_size = 1;
    double fast_decay = 0.5;  // per step decay of the two signed taker flow signals it watches
    double slow_decay = 0.9;
    int trend_lag = 5;        // steps back for the mid's recent change
    int fair_horizon = 10;    // steps ahead the fair value regression predicts
};

enum Owner : uint32_t { kBackground = 1, kNoise, kInformed, kMaker };

// the fair value regression's inputs: 1, touch imbalance (bid_qty - ask_qty) / (bid_qty + ask_qty),
// fast and slow decayed signed taker volume (lots, buys positive), and the mid's change over trend_lag steps
inline constexpr int kFeatures = 5;

// what the maker sees after each step; never the fair value
struct View {
    int t;
    int32_t bid, ask;          // best quotes of everyone else
    int32_t bid_qty, ask_qty;  // their size at those prices
    double mid;                // of everyone else's quotes
    double x[kFeatures];
    int inv;                   // lots
};

// micro-price states for the maker: imbalance in tenths, spreads of 1 to 4 ticks
inline constexpr int kMicroBuckets = 10, kMicroSpreads = 4, kMicroStates = kMicroBuckets * kMicroSpreads;

inline int micro_state(const View& v) {
    int32_t depth = v.bid_qty + v.ask_qty;
    if (depth <= 0) return -1;
    return micro_state(double(v.bid_qty) / depth, v.ask - v.bid, kMicroBuckets, kMicroSpreads);
}

struct Quotes {
    int32_t bid, ask;
    bool bid_on = true, ask_on = true;
};

struct Quoter {
    enum Kind { Fixed, Inventory, Flow, Micro } kind = Fixed;
    double half = 0.5;       // Fixed: distance either side of the mid
    double gamma = 0.01;     // risk aversion, per tick-lot
    double horizon = 300;    // steps of inventory risk the skew prices in
    int limit = 25;          // hard inventory limit, lots
    // calibrated on training days
    double var = 1;          // mid variance per step, ticks^2
    double k = 1;            // fill intensity decay, per tick
    double beta[kFeatures] = {};  // Flow: fair value shift per feature
    double micro[kMicroStates] = {};  // Micro: the micro-price's shift from the mid, by state

    // where the maker thinks the stock is worth, before inventory
    double fair(const View& v) const {
        double c = v.mid;
        if (kind == Flow)
            for (int i = 0; i < kFeatures; ++i) c += beta[i] * v.x[i];
        if (kind == Micro)
            if (int x = micro_state(v); x >= 0) c += micro[x];
        return c;
    }

    // avellaneda-stoikov with a fixed horizon instead of a closing time
    Quotes quote(const View& v) const {
        double r = fair(v), h = half;
        if (kind != Fixed) {
            double risk = gamma * var * horizon;
            r -= v.inv * risk;
            h = 0.5 * risk + std::log1p(gamma / k) / gamma;
        }
        Quotes q;
        q.bid = int32_t(std::floor(r - h));
        q.ask = int32_t(std::ceil(r + h));
        // post only: never cross what others show, or the maker becomes a taker
        q.bid = std::min(q.bid, v.ask - 1);
        q.ask = std::max(q.ask, v.bid + 1);
        if (q.bid >= q.ask) q.bid = q.ask - 1;
        q.bid_on = v.inv < limit;
        q.ask_on = v.inv > -limit;
        return q;
    }
};

// markout horizons in steps after a fill; 0 is the end of the same step
inline constexpr int kHorizons[4] = {0, 10, 60, 300};

struct DayStats {
    // maker, in $ (tick-lots)
    double pnl = 0;              // cash plus inventory at the closing mid
    double spread = 0;           // sum of s * (mid before the fill - price) * qty
    double markout[4] = {};      // sum of s * (mid h steps later - price) * qty
    double informed_pnl = 0, noise_pnl = 0;  // closing markout by who took the quote
    double informed_lots = 0, noise_lots = 0;
    double fills = 0, lots = 0;
    double inv_abs = 0;          // mean |inventory| over the session
    double inv_max = 0;
    // exposure, for fitting fill intensity against distance from the mid
    double quoted = 0, quoted_dist = 0;
    // market
    double mkt_spread = 0;       // mean spread of everyone else's quotes
    double track = 0;            // mean |mid - fair value|
    double volume = 0, informed_volume = 0;
    double mid_var = 0;          // variance of one minute mid changes, per step
    double fair_move = 0;        // fair value at the close minus the open
    double depth = 0;            // mean size at the touch per side, lots
    double behind = 0;           // mean size 1 to 5 ticks behind the touch per side, lots
    double takers = 0;           // taker orders that traded
    // every resting order that was hit, the maker's included: s·(mid before − price)·qty and
    // s·(mid a minute later − price)·qty, the measures a real day's feed gives
    double rest_edge = 0, rest_markout = 0, rest_lots = 0;
    // Micro: squared error of its shift against the mid's change over fair_horizon steps, and of zero
    double micro_sse = 0, micro_sst = 0;
};

// one seeded session; the fair value path and every arrival come from streams keyed by
// (seed, day), so two quoters run on the same day see the same market until they trade in it.
// fit, if given, collects View::x -> mid change over fair_horizon steps; micro collects the
// touch's transitions step to step
DayStats run_day(const Params& p, const Quoter& q, uint64_t seed, int day, Book& book, Ols* fit = nullptr,
                 MicroPrice* micro = nullptr);

// days 0..days-1 across threads, returned in day order. fits, if given, gets one per day, merged
// in order by the caller, so no result depends on the thread count
std::vector<DayStats> run_days(const Params& p, const Quoter& q, uint64_t seed, int days, int threads,
                               std::vector<Ols>* fits = nullptr, MicroPrice* micro = nullptr);

// the market's parameters as "name value" lines, for a market fitted to a real stock
bool read_params(const char* path, Params& p);
void write_params(FILE* f, const Params& p);
