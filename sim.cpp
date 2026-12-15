#include "sim.h"

#include <atomic>
#include <cassert>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "rng.h"

namespace {

struct Touch {
    int32_t bid, ask, bid_qty, ask_qty;
};

// the book's top as seen by the maker, with its own quotes taken out
Touch others(const Book& b, OrderId mb, OrderId ma) {
    Touch o{b.best_bid(), b.best_ask(), 0, 0};
    if (o.bid >= 0) {
        o.bid_qty = b.qty_at(Side::Buy, o.bid);
        if (b.px_of(mb) == o.bid) o.bid_qty -= b.qty_of(mb);
        if (o.bid_qty == 0) {
            o.bid = b.bid_at_or_below(o.bid - 1);
            o.bid_qty = b.qty_at(Side::Buy, o.bid);
        }
    }
    if (o.ask < b.ticks()) {
        o.ask_qty = b.qty_at(Side::Sell, o.ask);
        if (b.px_of(ma) == o.ask) o.ask_qty -= b.qty_of(ma);
        if (o.ask_qty == 0) {
            o.ask = b.ask_at_or_above(o.ask + 1);
            o.ask_qty = b.qty_at(Side::Sell, o.ask);
        }
    }
    return o;
}

struct MakerFill {
    int t, sgn;  // sgn +1 when the maker bought
    int32_t px, qty;
    double mid;  // everyone else's mid just before the taker arrived
    uint32_t taker;
};

}  // namespace

DayStats run_day(const Params& p, const Quoter& q, uint64_t seed, int day, Book& book, Ols* fit, MicroPrice* micro) {
    book.clear();
    // one stream per process, so a quoter's choices never shift another process's draws
    Rng rv(seed_of(seed, uint64_t(day), 1)), rb(seed_of(seed, uint64_t(day), 2)),
        rn(seed_of(seed, uint64_t(day), 3)), ri(seed_of(seed, uint64_t(day), 4));

    constexpr int W = 4096;  // expiry wheel; lifetimes are capped below one turn
    std::vector<std::vector<OrderId>> wheel(W);
    std::vector<Fill> fills;
    fills.reserve(64);
    std::vector<MakerFill> mine, hit;  // the maker's fills, and every resting order's
    const bool states = micro || q.kind == Quoter::Micro;
    std::vector<int> state(states ? size_t(p.steps) : 0);
    std::vector<double> shift(q.kind == Quoter::Micro ? size_t(p.steps) : 0);
    std::vector<OrderId> stale;
    std::vector<double> hist(size_t(p.bg_lag + 1), p.start);
    std::vector<double> mid(size_t(p.steps)), xs(fit ? size_t(p.steps) * kFeatures : 0);
    std::vector<double> recent(size_t(p.trend_lag), p.start);  // last trend_lag mids, warmup included

    const int32_t ticks = book.ticks();
    double fair = p.start, ref = p.start, open_fair = p.start;
    double fast = 0, slow = 0, step_flow = 0, cash = 0;
    int inv = 0;
    OrderId mb = kNoOrder, ma = kNoOrder;
    DayStats s;
    double spread_steps = 0;

    auto mid_of = [&](const Touch& o) {
        return o.bid >= 0 && o.ask < ticks ? 0.5 * (o.bid + o.ask) : ref;
    };
    auto settle = [&](double m, int t) {
        if (t >= 0 && !fills.empty()) s.takers += 1;
        for (const Fill& f : fills) {
            if (t >= 0) {
                s.volume += f.qty;
                if (f.taker_owner == kInformed) s.informed_volume += f.qty;
                hit.push_back(MakerFill{t, f.taker_side == Side::Buy ? -1 : 1, f.px, f.qty, m, f.taker_owner});
            }
            step_flow += f.taker_side == Side::Buy ? f.qty : -f.qty;
            if (f.maker_owner != kMaker) continue;
            int sgn = f.taker_side == Side::Buy ? -1 : 1;
            inv += sgn * f.qty;
            cash -= double(sgn) * f.px * f.qty;
            mine.push_back(MakerFill{t, sgn, f.px, f.qty, m, f.taker_owner});
        }
        fills.clear();
    };

    for (int t = -p.warmup; t < p.steps; ++t) {
        const int n = t + p.warmup;

        // fair value; three draws every step whatever happens
        double z = rv.normal(), u = rv.uniform(), up = rv.uniform();
        fair += p.sigma * z + (u < p.jump_p ? (up < 0.5 ? -p.jump : p.jump) : 0);
        if (t == 0) open_fair = fair;

        // background makers: expiries, quotes that crossed the lagged fair value, then new orders
        hist[size_t(n % (p.bg_lag + 1))] = fair;
        const double lagged = n >= p.bg_lag ? hist[size_t((n - p.bg_lag) % (p.bg_lag + 1))] : p.start;
        auto& due = wheel[n % W];
        for (OrderId id : due) book.cancel(id);
        due.clear();
        auto mark = [&](OrderId id, uint32_t who, int32_t) {
            if (who == kBackground) stale.push_back(id);
        };
        for (int32_t a = book.best_ask(); a < ticks && a <= lagged; a = book.ask_at_or_above(a + 1)) book.each_at(Side::Sell, a, mark);
        for (int32_t b = book.best_bid(); b >= 0 && b >= lagged; b = book.bid_at_or_below(b - 1)) book.each_at(Side::Buy, b, mark);
        for (OrderId id : stale) book.cancel(id);
        stale.clear();
        // the deep group draws nothing when it's off, so the hand-built market's streams are untouched
        for (int sd = 0; sd < 4; ++sd) {
            const bool deep = sd >= 2;
            if (deep && p.bg_deep <= 0) break;
            int k = rb.poisson(deep ? p.bg_deep : p.bg_rate);
            for (int i = 0; i < k; ++i) {
                int d = deep ? 1 + rb.below(p.bg_deep_ticks) : rb.geometric(p.bg_offset);
                int32_t size = 1 + rb.below(p.bg_max);
                int life = std::min(W - 1, 1 + rb.geometric(1.0 / p.bg_life));
                // post only, like the maker
                OrderId id = sd % 2 == 0
                    ? book.limit(Side::Buy, std::min(int32_t(std::ceil(lagged)) - 1 - d, book.best_ask() - 1), size, kBackground, fills)
                    : book.limit(Side::Sell, std::max(int32_t(std::floor(lagged)) + 1 + d, book.best_bid() + 1), size, kBackground, fills);
                assert(fills.empty());
                if (id != kNoOrder) wheel[(n + life) % W].push_back(id);
            }
        }

        // informed takers sweep whatever is mispriced by more than their edge
        int ni = ri.poisson(p.inf_rate);
        for (int i = 0; i < ni; ++i) {
            double m = mid_of(others(book, mb, ma));
            if (book.best_ask() < ticks && book.best_ask() <= fair - p.inf_edge)
                book.ioc(Side::Buy, int32_t(std::floor(fair - p.inf_edge)), p.inf_size, kInformed, fills);
            else if (book.best_bid() >= 0 && book.best_bid() >= fair + p.inf_edge)
                book.ioc(Side::Sell, int32_t(std::ceil(fair + p.inf_edge)), p.inf_size, kInformed, fills);
            settle(m, t);
        }

        // noise takers
        int nn = rn.poisson(p.noise_rate);
        for (int i = 0; i < nn; ++i) {
            Side sd = rn.coin(0.5) ? Side::Buy : Side::Sell;
            int32_t size = 1 + rn.geometric(p.noise_size);
            double m = mid_of(others(book, mb, ma));
            book.market(sd, size, kNoise, fills);
            settle(m, t);
        }

        Touch o = others(book, mb, ma);
        double m = mid_of(o);
        ref = m;
        fast = p.fast_decay * fast + step_flow;
        slow = p.slow_decay * slow + step_flow;
        step_flow = 0;
        double& back = recent[size_t(n % p.trend_lag)];
        double trend = m - back;
        back = m;
        if (t < 0) continue;

        mid[size_t(t)] = m;
        if (o.bid >= 0 && o.ask < ticks) {
            s.mkt_spread += o.ask - o.bid;
            ++spread_steps;
        }
        s.track += std::abs(m - fair);
        s.inv_abs += std::abs(inv);
        s.inv_max = std::max(s.inv_max, double(std::abs(inv)));
        int32_t depth = o.bid_qty + o.ask_qty;
        s.depth += 0.5 * depth;
        int32_t further = 0;
        for (int32_t j = 1; j <= 5; ++j)
            further += (o.bid >= 0 ? book.qty_at(Side::Buy, o.bid - j) : 0) + (o.ask < ticks ? book.qty_at(Side::Sell, o.ask + j) : 0);
        s.behind += 0.5 * further;
        View v{t, o.bid, o.ask, o.bid_qty, o.ask_qty, m,
               {1, depth > 0 ? double(o.bid_qty - o.ask_qty) / depth : 0, fast, slow, trend}, inv};
        if (fit) std::copy(v.x, v.x + kFeatures, xs.begin() + std::ptrdiff_t(size_t(t) * kFeatures));
        if (states) state[size_t(t)] = o.bid >= 0 && o.ask < ticks ? micro_state(v) : -1;
        if (q.kind == Quoter::Micro) shift[size_t(t)] = q.fair(v) - m;

        // the maker requotes; an unchanged price keeps its place in the queue
        Quotes qt = q.quote(v);
        bool keep_b = qt.bid_on && book.px_of(mb) == qt.bid;
        bool keep_a = qt.ask_on && book.px_of(ma) == qt.ask;
        if (!keep_b) {
            book.cancel(mb);
            mb = kNoOrder;
        }
        if (!keep_a) {
            book.cancel(ma);
            ma = kNoOrder;
        }
        if (!keep_b && qt.bid_on) mb = book.limit(Side::Buy, qt.bid, p.mm_size, kMaker, fills);
        if (!keep_a && qt.ask_on) ma = book.limit(Side::Sell, qt.ask, p.mm_size, kMaker, fills);
        assert(fills.empty());
        if (qt.bid_on) {
            s.quoted += 1;
            s.quoted_dist += m - qt.bid;
        }
        if (qt.ask_on) {
            s.quoted += 1;
            s.quoted_dist += qt.ask - m;
        }
    }

    const size_t N = size_t(p.steps);
    const double close = mid[N - 1];
    s.pnl = cash + inv * close;
    s.fair_move = fair - open_fair;
    for (const MakerFill& f : mine) {
        double sg = f.sgn, qty = f.qty;
        s.spread += sg * (f.mid - f.px) * qty;
        for (int i = 0; i < 4; ++i) {
            size_t at = std::min(N - 1, size_t(f.t + kHorizons[i]));
            s.markout[i] += sg * (mid[at] - f.px) * qty;
        }
        double fin = sg * (close - f.px) * qty;
        if (f.taker == kInformed) {
            s.informed_pnl += fin;
            s.informed_lots += qty;
        } else {
            s.noise_pnl += fin;
            s.noise_lots += qty;
        }
        s.fills += 1;
        s.lots += qty;
    }
    // over a minute, so the bounce between bid and ask washes out
    constexpr size_t L = 60;
    for (size_t t = L; t < N; ++t) s.mid_var += (mid[t] - mid[t - L]) * (mid[t] - mid[t - L]);
    s.mid_var /= double((N - L) * L);
    s.mkt_spread /= std::max(1.0, spread_steps);
    s.track /= double(N);
    s.inv_abs /= double(N);
    s.depth /= double(N);
    s.behind /= double(N);
    for (const MakerFill& f : hit) {
        double sg = f.sgn, qty = f.qty;
        s.rest_edge += sg * (f.mid - f.px) * qty;
        s.rest_markout += sg * (mid[std::min(N - 1, size_t(f.t) + L)] - f.px) * qty;
        s.rest_lots += qty;
    }
    if (micro)
        for (size_t t = 0; t + 1 < N; ++t)
            if (state[t] >= 0 && state[t + 1] >= 0) micro->add(state[t], state[t + 1], mid[t + 1] - mid[t]);
    if (q.kind == Quoter::Micro)
        for (size_t t = 0; t + size_t(p.fair_horizon) < N; ++t) {
            double y = mid[t + size_t(p.fair_horizon)] - mid[t];
            s.micro_sse += (y - shift[t]) * (y - shift[t]);
            s.micro_sst += y * y;
        }

    if (fit) {
        for (size_t t = 0; t + size_t(p.fair_horizon) < N; ++t) {
            fit->add(&xs[t * kFeatures], mid[t + size_t(p.fair_horizon)] - mid[t]);
        }
    }
    return s;
}

std::vector<DayStats> run_days(const Params& p, const Quoter& q, uint64_t seed, int days, int threads,
                               std::vector<Ols>* fits, MicroPrice* micro) {
    std::vector<DayStats> out(static_cast<size_t>(days));
    if (fits) fits->assign(size_t(days), Ols(kFeatures));
    std::atomic<int> next{0};
    std::mutex merge;
    auto work = [&] {
        Book book(p.ticks, 4096);
        MicroPrice mine(kMicroBuckets, kMicroSpreads);
        for (int d; (d = next++) < days;)
            out[size_t(d)] = run_day(p, q, seed, d, book, fits ? &(*fits)[size_t(d)] : nullptr, micro ? &mine : nullptr);
        if (micro) {
            std::lock_guard<std::mutex> lock(merge);
            micro->merge(mine);
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) pool.emplace_back(work);
    for (auto& t : pool) t.join();
    return out;
}

namespace {

struct Field {
    const char* name;
    double Params::*real;
    int Params::*whole;
};

const Field kFields[] = {
    {"sigma", &Params::sigma, nullptr},         {"jump_p", &Params::jump_p, nullptr},
    {"jump", &Params::jump, nullptr},           {"bg_lag", nullptr, &Params::bg_lag},
    {"bg_rate", &Params::bg_rate, nullptr},     {"bg_offset", &Params::bg_offset, nullptr},
    {"bg_life", &Params::bg_life, nullptr},     {"bg_max", nullptr, &Params::bg_max},
    {"noise_rate", &Params::noise_rate, nullptr}, {"noise_size", &Params::noise_size, nullptr},
    {"inf_rate", &Params::inf_rate, nullptr},   {"inf_edge", &Params::inf_edge, nullptr},
    {"inf_size", nullptr, &Params::inf_size},   {"bg_deep", &Params::bg_deep, nullptr},
    {"bg_deep_ticks", nullptr, &Params::bg_deep_ticks},
};

}  // namespace

bool read_params(const char* path, Params& p) {
    FILE* f = std::fopen(path, "r");
    if (!f) return false;
    char name[64];
    double v;
    bool ok = true;
    while (std::fscanf(f, "%63s %lf", name, &v) == 2) {
        bool known = false;
        for (const Field& k : kFields)
            if (!std::strcmp(name, k.name)) {
                if (k.real) p.*k.real = v;
                else p.*k.whole = int(v);
                known = true;
            }
        ok = ok && known;
    }
    std::fclose(f);
    return ok;
}

void write_params(FILE* f, const Params& p) {
    for (const Field& k : kFields) {
        if (k.real) std::fprintf(f, "%s %.6g\n", k.name, p.*k.real);
        else std::fprintf(f, "%s %d\n", k.name, p.*k.whole);
    }
}
