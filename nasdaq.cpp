// a day of nasdaq's itch feed, a few stocks at a time: rebuilds each book, checks it against
// what nasdaq reported, times the engine on the real flow, and measures what a market maker
// cares about: adverse selection, queue imbalance and the micro-price
//   ./nasdaq [-r replays] [-t targets.txt] data/MSFT.itch ...
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "feed.h"
#include "micro.h"
#include "sim.h"
#include "stats.h"
#include "timing.h"

namespace {

constexpr uint64_t kSec = 1000000000ull;
constexpr uint64_t kOpen = 34200 * kSec;   // 9:30
constexpr uint64_t kSplit = 45900 * kSec;  // 12:45: micro-price fit before, scored after
constexpr uint64_t kClose = 57600 * kSec;  // 16:00
constexpr uint64_t kStep = kSec / 10;      // the clock grid
constexpr size_t kGrid = size_t((kClose - kOpen) / kStep);
constexpr int kSpreads = 2;                // micro-price states: 1 and 2 tick spreads
const double kHorizon[4] = {1, 10, 60, 300};  // markouts, seconds
const char* kKind[5] = {"add", "delete", "partial cancel", "execute", "replace"};

struct Top {
    int32_t bid, ask;  // ticks
    int64_t bq, aq;    // shares at them
    bool both() const { return bq > 0 && aq > 0; }
    double mid() const { return 0.5 * (bid + ask); }
    double imbalance() const { return double(bq) / double(bq + aq); }
    bool operator==(const Top&) const = default;
};

// shares 1 to 5 ticks behind the touch, both sides
int64_t behind(const Book& b) {
    int64_t q = 0;
    for (int32_t j = 1; j <= 5; ++j) q += b.qty_at(Side::Buy, b.best_bid() - j) + b.qty_at(Side::Sell, b.best_ask() + j);
    return q;
}

Top top(const Book& b) {
    Top t{b.best_bid(), b.best_ask(), 0, 0};
    t.bq = b.qty_at(Side::Buy, t.bid);
    t.aq = b.qty_at(Side::Sell, t.ask);
    return t;
}

struct PassiveFill {
    uint64_t ns;
    int sgn;  // +1 when the resting order bought
    double px, shares, mid;
};

struct Sample {
    uint64_t ns;
    Top t;
};

struct Report {
    std::string name;
    uint64_t messages = 0;
    FeedChecks checks;
    size_t replay_errors = 0;
    double open = 0, close = 0;  // mids, $
    // the session on a one second grid
    double spread = 0, one_tick = 0, depth = 0, behind = 0, mid_var = 0;
    double takers = 0, size = 0, visible_lots = 0, hidden_share = 0, cross_lots = 0;
    // displayed orders that were hit, per lot
    double fill_lots = 0, edge = 0, markout[4] = {}, lost = 0;
    // queue imbalance and the next mid move
    double up[10] = {}, seen[10] = {}, accuracy = 0, moves = 0;
    // micro-price, fit before 12:45 and scored after
    double coverage = 0, r2[4][3] = {};  // [next change, 1 s, 10 s, 60 s][weighted mid, g1, micro-price]
    std::vector<double> g;
    // the simulator's fair value regression on this day: in sample (morning), out of sample (afternoon)
    double flow_r2[2] = {};
    std::vector<double> flow_beta;
    // engine
    size_t ops = 0, peak = 0;
    double feed_rate = 0, lat[5] = {};  // mean, p50, p90, p99, p99.9
    double dropped = 0;  // share of readings left out as preempted
};

std::vector<uint8_t> load(const char* path) {
    std::vector<uint8_t> v;
    FILE* f = std::fopen(path, "rb");
    if (!f) return v;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    v.resize(size_t(n));
    if (std::fread(v.data(), 1, v.size(), f) != v.size()) v.clear();
    std::fclose(f);
    return v;
}

void run(Book& b, const Op& o, std::vector<Fill>& fills) {
    switch (o.kind) {
    case Op::Add: b.limit(o.side, o.px, o.qty, 0, fills); break;
    case Op::Delete: b.cancel(o.id); break;
    case Op::Reduce: b.reduce(o.id, o.qty); break;
    case Op::Execute: b.ioc(o.side, o.px, o.qty, 0, fills); break;
    case Op::Replace:
        b.cancel(o.id);
        b.limit(o.side, o.px, o.qty, 0, fills);
        break;
    }
}

Report analyze(const std::string& name, const std::vector<uint8_t>& raw, int replays, const ClockCost& cc,
               std::vector<double> (&by_kind)[5]) {
    Report R;
    R.name = name;
    itch::Msg m;
    size_t n;

    // the ladder spans every price an order is entered at
    uint64_t hi = 0;
    for (itch::Reader rd{raw.data(), raw.data() + raw.size()}; const uint8_t* p = rd.next(n);) {
        ++R.messages;
        if (itch::decode(p, n, m) && (m.type == 'A' || m.type == 'F' || m.type == 'U')) hi = std::max<uint64_t>(hi, m.price);
    }
    const int32_t ticks = int32_t(std::min<uint64_t>(hi / 100 + 2, 1 << 22));

    Feed f(ticks);
    std::vector<Op> ops;
    f.ops = &ops;
    std::vector<Top> grid(kGrid);
    std::vector<int64_t> back(kGrid);
    std::vector<Sample> samples;
    std::vector<PassiveFill> fills;
    size_t g = 0;
    uint64_t last_ns = 0;
    int last_sgn = 0;
    double vis = 0, hid = 0, cross = 0;
    Top prev = top(f.book);
    for (itch::Reader rd{raw.data(), raw.data() + raw.size()}; const uint8_t* p = rd.next(n);) {
        if (!itch::decode(p, n, m)) continue;
        // a grid point holds the book as messages strictly before it left it
        for (; g < kGrid && kOpen + g * kStep <= m.ns; ++g) {
            grid[g] = prev;
            back[g] = behind(f.book);
        }
        Event e = f.apply(m);
        R.peak = std::max(R.peak, f.book.orders());
        Top now = top(f.book);
        if (m.ns >= kOpen && m.ns < kClose) {
            if (e.kind == Event::Trade && e.sgn != 0) {
                if (prev.both()) fills.push_back({m.ns, e.sgn, e.px, double(e.shares), prev.mid()});
                vis += double(e.shares);
                // one taker sweeping several resting orders sends them all at one timestamp
                if (m.ns != last_ns || e.sgn != last_sgn) R.takers += 1;
                last_ns = m.ns;
                last_sgn = e.sgn;
            } else if (e.kind == Event::Trade) {
                hid += double(e.shares);
            } else if (e.kind == Event::Cross) {
                cross += double(e.shares);
            }
            if (!(now == prev) && now.both()) samples.push_back({m.ns, now});
        }
        prev = now;
    }
    for (; g < kGrid; ++g) {
        grid[g] = prev;
        back[g] = behind(f.book);
    }
    R.checks = f.checks;
    R.ops = ops.size();

    // mids on the grid, carried through any moment one side is empty
    std::vector<double> mid(kGrid);
    double carry = 0;
    for (size_t i = 0; i < kGrid; ++i)
        if (grid[i].both()) {
            carry = grid[i].mid();
            break;
        }
    for (size_t i = 0; i < kGrid; ++i) mid[i] = carry = grid[i].both() ? grid[i].mid() : carry;
    auto mid_at = [&](double ns) {
        double k = std::ceil((ns - double(kOpen)) / double(kStep));
        return mid[size_t(std::clamp(k, 0.0, double(kGrid - 1)))];
    };
    R.open = mid.front() / 100;
    R.close = mid.back() / 100;

    // the session on a one second grid, as the simulator measures its own
    const size_t S = kGrid / 10;
    double both = 0, one = 0, both100 = 0;
    for (size_t i = 0; i < kGrid; ++i)
        if (grid[i].both()) {
            both100 += 1;
            one += grid[i].ask - grid[i].bid == 1;
        }
    for (size_t s = 0; s < S; ++s) {
        const Top& t = grid[s * 10];
        if (!t.both()) continue;
        both += 1;
        R.spread += t.ask - t.bid;
        R.depth += 0.5 * double(t.bq + t.aq) / 100;
        R.behind += 0.5 * double(back[s * 10]) / 100;
    }
    R.spread /= both;
    R.depth /= both;
    R.behind /= both;
    R.one_tick = one / both100;
    for (size_t s = 60; s < S; ++s) {
        double d = mid[s * 10] - mid[(s - 60) * 10];
        R.mid_var += d * d;
    }
    R.mid_var /= double((S - 60) * 60);
    R.visible_lots = vis / 100;
    R.size = R.visible_lots / R.takers;
    R.takers /= double(S);
    R.hidden_share = hid / (vis + hid);
    R.cross_lots = cross / 100;

    // markouts of the resting orders that were hit, per 100 shares: s·(mid later − price)
    double lots = 0;
    for (const PassiveFill& x : fills) {
        double q = x.shares / 100;
        lots += q;
        R.edge += x.sgn * (x.mid - x.px) * q;
        for (int h = 0; h < 4; ++h) R.markout[h] += x.sgn * (mid_at(double(x.ns) + kHorizon[h] * double(kSec)) - x.px) * q;
    }
    R.fill_lots = lots;
    R.edge /= lots;
    for (double& x : R.markout) x /= lots;
    R.lost = (R.edge - R.markout[2]) / R.edge;

    // queue imbalance against the direction of the next mid move, in event time
    std::vector<size_t> next(samples.size(), SIZE_MAX);
    for (size_t i = samples.size(); i-- > 0;)
        if (i + 1 < samples.size())
            next[i] = samples[i + 1].t.mid() != samples[i].t.mid() ? i + 1 : next[i + 1];
    double right = 0, called = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        if (next[i] == SIZE_MAX) continue;
        double I = samples[i].t.imbalance();
        bool up = samples[next[i]].t.mid() > samples[i].t.mid();
        int b = std::min(9, int(I * 10));
        R.up[b] += up;
        R.seen[b] += 1;
        R.moves += 1;
        if (I != 0.5) {
            called += 1;
            right += (I > 0.5) == up;
        }
    }
    R.accuracy = right / called;

    // micro-price: fit on the morning's transitions, score on the afternoon
    MicroPrice mp(10, kSpreads);
    auto state = [&](const Top& t) { return mp.state(t.imbalance(), t.ask - t.bid); };
    double on = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        on += state(samples[i].t) >= 0;
        if (i + 1 < samples.size() && samples[i + 1].ns < kSplit) {
            int x = state(samples[i].t), y = state(samples[i + 1].t);
            if (x >= 0 && y >= 0) mp.add(x, y, samples[i + 1].t.mid() - samples[i].t.mid());
        }
    }
    R.coverage = on / double(samples.size());
    mp.solve();
    double sse[4][4] = {};  // [horizon][zero, weighted mid, g1, micro-price]
    for (size_t i = 0; i < samples.size(); ++i) {
        const Sample& s = samples[i];
        int x = state(s.t);
        if (s.ns < kSplit || x < 0 || next[i] == SIZE_MAX) continue;
        double pred[4] = {0, (s.t.ask - s.t.bid) * (s.t.imbalance() - 0.5), mp.g1(x), mp.g(x)};
        double y[4] = {samples[next[i]].t.mid() - s.t.mid(), 0, 0, 0};
        bool ok[4] = {true, false, false, false};
        for (int h = 0; h < 3; ++h) {
            double at = double(s.ns) + kHorizon[h] * double(kSec);
            ok[h + 1] = at < double(kClose);
            y[h + 1] = mid_at(at) - s.t.mid();
        }
        for (int h = 0; h < 4; ++h)
            if (ok[h])
                for (int k = 0; k < 4; ++k) sse[h][k] += (y[h] - pred[k]) * (y[h] - pred[k]);
    }
    for (int h = 0; h < 4; ++h)
        for (int k = 0; k < 3; ++k) R.r2[h][k] = 1 - sse[h][k + 1] / sse[h][0];
    for (int x = 0; x < mp.states(); ++x) R.g.push_back(mp.g(x));

    // the Flow quoter's regression, same inputs as the simulator builds them, on a one second grid
    {
        const Params sp;
        std::vector<double> flow(S, 0.0);
        for (const PassiveFill& q : fills) {
            // the taker's side, in lots, counted at the end of the second it traded in
            size_t s = size_t((q.ns - kOpen) / kSec) + 1;
            if (s < S) flow[s] -= q.sgn * q.shares / 100;
        }
        const size_t split = size_t((kSplit - kOpen) / kSec), lag = size_t(sp.trend_lag), ahead = size_t(sp.fair_horizon);
        Ols train(kFeatures), test(kFeatures);
        double fast = 0, slow = 0;
        for (size_t s = 0; s < S; ++s) {
            fast = sp.fast_decay * fast + flow[s];
            slow = sp.slow_decay * slow + flow[s];
            const Top& t = grid[s * 10];
            if (s < lag || s + ahead >= S || !t.both()) continue;
            double x[kFeatures] = {1, double(t.bq - t.aq) / double(t.bq + t.aq), fast, slow, mid[s * 10] - mid[(s - lag) * 10]};
            double y = mid[(s + ahead) * 10] - mid[s * 10];
            // the 10 s ahead stays inside its own half
            if (s + ahead < split) train.add(x, y);
            else if (s >= split) test.add(x, y);
        }
        R.flow_beta = train.solve();
        R.flow_r2[0] = train.r2(R.flow_beta);
        R.flow_r2[1] = test.r2(R.flow_beta);
    }

    // the engine. end to end first: decode, look up the order, update the book
    f.ops = nullptr;
    std::vector<double> walls;
    for (int r = 0; r < 5; ++r) {
        f.clear();
        auto t0 = Clock::now();
        for (itch::Reader rd{raw.data(), raw.data() + raw.size()}; const uint8_t* p = rd.next(n);)
            if (itch::decode(p, n, m)) f.apply(m);
        walls.push_back(std::chrono::duration<double>(Clock::now() - t0).count());
    }
    std::sort(walls.begin(), walls.end());
    R.feed_rate = double(R.messages) / walls[2];

    // then each book operation alone, replayed with the ids the first pass recorded. an
    // untimed replay first checks they still name the right orders
    std::vector<Fill> fl;
    fl.reserve(256);
    Book& b = f.book;
    b.clear();
    for (const Op& o : ops) {
        if ((o.kind == Op::Delete || o.kind == Op::Replace || o.kind == Op::Reduce) && !b.live(o.id)) ++R.replay_errors;
        run(b, o, fl);
        fl.clear();
    }
    PerOp per(ops.size());
    for (int r = 0; r < replays; ++r) {
        b.clear();
        for (size_t i = 0; i < ops.size(); ++i) {
            per.add(i, timed([&] { run(b, ops[i], fl); }));
            fl.clear();
        }
    }
    R.dropped = double(per.dropped) / double(per.readings);
    std::vector<double> lat(ops.size());
    double mean = 0;
    for (size_t i = 0; i < ops.size(); ++i) {
        lat[i] = per.mean(i, replays, cc.overhead);
        mean += lat[i] / double(ops.size());
        by_kind[ops[i].kind].push_back(lat[i]);
    }
    R.lat[0] = mean;
    R.lat[1] = pct(lat, 0.5);
    R.lat[2] = pct(lat, 0.9);
    R.lat[3] = pct(lat, 0.99);
    R.lat[4] = pct(lat, 0.999);
    return R;
}

std::string base(const std::string& path) {
    std::string s = path.substr(path.find_last_of('/') + 1);
    return s.substr(0, s.find('.'));
}

}  // namespace

int main(int argc, char** argv) {
    int replays = 16;
    const char* targets = nullptr;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-r") && i + 1 < argc) replays = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "-t") && i + 1 < argc) targets = argv[++i];
        else files.push_back(argv[i]);
    }
    if (files.empty() || replays < 1) {
        std::fprintf(stderr, "usage: nasdaq [-r replays] [-t targets.txt] data/SYMBOL.itch ...\n");
        return 1;
    }

    const ClockCost cc = clock_cost();
    std::vector<Report> reps;
    std::vector<double> by_kind[5];
    for (const std::string& path : files) {
        std::vector<uint8_t> raw = load(path.c_str());
        if (raw.empty()) {
            std::fprintf(stderr, "can't read %s; see fetch.sh and the README\n", path.c_str());
            return 1;
        }
        std::fprintf(stderr, "%s\n", path.c_str());
        reps.push_back(analyze(base(path), raw, replays, cc, by_kind));
    }

    std::printf("# A day of Nasdaq\n\n");
    std::printf("Generated by `./nasdaq -r %d", replays);
    for (const std::string& p : files) std::printf(" %s", p.c_str());
    std::printf("` on %s, built with %s. The data is Nasdaq's TotalView-ITCH 5.0 feed for 30 July 2019, every order "
                "message for each stock from 4:00 to 20:00, from Nasdaq's public sample files. Market statistics cover "
                "9:30 to 16:00. Prices are in ticks of $0.01 and money per lot of 100 shares, as in the simulator.\n\n",
                cpu().c_str(), compiler());

    std::printf("## The stocks\n\n");
    std::printf("Depths are per side, on a one second grid; behind is the size 1 to 5 ticks back from the touch.\n\n");
    std::printf("| Stock | mid at 9:30 | messages | mean spread | time at one tick | depth at the touch | behind | takers/s | lots per taker | hidden share of volume |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps)
        std::printf("| %s | $%.2f | %llu | %.2f ticks | %.0f%% | %.1f lots | %.1f lots | %.2f | %.2f | %.0f%% |\n", r.name.c_str(),
                    r.open, (unsigned long long)r.messages, r.spread, 100 * r.one_tick, r.depth, r.behind, r.takers, r.size,
                    100 * r.hidden_share);

    std::printf("\n## Rebuilding the book\n\n");
    std::printf("Every add, cancel, replace and execution goes through the engine. Nasdaq names the resting order each "
                "execution hit; the last column counts how often that was the order the engine had first in line at the "
                "best price, so the engine's price-time priority picked it too.\n\n");
    std::printf("| Stock | adds | cancels and deletes | replaces | executions | unknown orders | adds through the far side | replay errors | first in line |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps) {
        const FeedChecks& c = r.checks;
        std::printf("| %s | %llu | %llu | %llu | %llu | %llu | %llu | %zu | %.3f%% |\n", r.name.c_str(), (unsigned long long)c.adds,
                    (unsigned long long)(c.cancels + c.deletes), (unsigned long long)c.replaces,
                    (unsigned long long)c.executions, (unsigned long long)c.unknown, (unsigned long long)c.crossing,
                    r.replay_errors, 100.0 * double(c.in_line) / double(c.executions));
    }
    std::printf("\nExecutions at a price other than the order's own (%s), which come from the opening and closing crosses, "
                "go straight to the order they name.",
                [&] {
                    static char b[64];
                    uint64_t w = 0;
                    for (const Report& r : reps) w += r.checks.with_price;
                    std::snprintf(b, sizeof b, "%llu of them", (unsigned long long)w);
                    return b;
                }());
    {
        uint64_t off = 0, sub = 0;
        for (const Report& r : reps) {
            off += r.checks.off_ladder;
            sub += r.checks.sub_penny;
        }
        std::printf(" %llu orders were priced off the ladder and %llu at a fraction of a cent.\n\n", (unsigned long long)off,
                    (unsigned long long)sub);
    }

    std::printf("## The engine on real order flow\n\n");
    std::printf("End to end is decoding each message, finding the order and updating the book, timed over whole passes "
                "(median of 5). Per operation is the book alone, each operation timed in each of %d replays and averaged, "
                "less the clock's own cost (%.1f ns), as in [bench.md](bench.md). Readings over %.0f ns, where the thread "
                "lost its core, are left out: %.4f%% of them.\n\n",
                replays, cc.overhead, kPreempted, [&] {
                    double d = 0;
                    for (const Report& r : reps) d += 100 * r.dropped / double(reps.size());
                    return d;
                }());
    std::printf("| Stock | book operations | most orders resting | end to end | mean | p50 | p90 | p99 | p99.9 |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps)
        std::printf("| %s | %zu | %zu | %.1fM msgs/s | %.1f ns | %.1f ns | %.1f ns | %.1f ns | %.1f ns |\n", r.name.c_str(), r.ops,
                    r.peak, r.feed_rate / 1e6, r.lat[0], r.lat[1], r.lat[2], r.lat[3], r.lat[4]);
    std::printf("\nBy operation, every stock pooled:\n\n");
    std::printf("| Operation | count | mean | p50 | p99 | p99.9 |\n");
    std::printf("|---|---:|---:|---:|---:|---:|\n");
    for (int k = 0; k < 5; ++k) {
        const std::vector<double>& v = by_kind[k];
        if (v.empty()) continue;
        double mean = 0;
        for (double x : v) mean += x / double(v.size());
        std::printf("| %s | %zu | %.1f ns | %.1f ns | %.1f ns | %.1f ns |\n", kKind[k], v.size(), mean, pct(v, 0.5), pct(v, 0.99),
                    pct(v, 0.999));
    }

    std::printf("\n## Adverse selection on displayed orders\n\n");
    std::printf("For every displayed order that was hit, s·(mid h later − fill price), s = +1 when it bought, per lot. "
                "The edge is against the mid just before the fill. Rebates and fees are not included.\n\n");
    std::printf("| Stock | lots | edge | 1 s | 10 s | 60 s | 300 s | lost by 60 s |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps)
        std::printf("| %s | %.0f | %.3f | %.3f | %.3f | %.3f | %.3f | %.0f%% |\n", r.name.c_str(), r.fill_lots, r.edge, r.markout[0],
                    r.markout[1], r.markout[2], r.markout[3], 100 * r.lost);
    std::printf("\n## Queue imbalance\n\n");
    std::printf("I = bid size / (bid size + ask size) at the touch, sampled at every change of the touch. The table gives "
                "how often the mid's next move was up, by I, and how often \"up when I > 1/2\" called it.\n\n");
    std::printf("| Stock | moves | I < 0.1 | 0.1–0.2 | 0.2–0.3 | 0.3–0.4 | 0.4–0.5 | 0.5–0.6 | 0.6–0.7 | 0.7–0.8 | 0.8–0.9 | ≥ 0.9 | called |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps) {
        std::printf("| %s | %.0f", r.name.c_str(), r.moves);
        for (int b = 0; b < 10; ++b) std::printf(" | %.0f%%", 100 * r.up[b] / std::max(1.0, r.seen[b]));
        std::printf(" | %.1f%% |\n", 100 * r.accuracy);
    }

    std::printf("\n## Micro-price, out of sample\n\n");
    std::printf("Fit on transitions before 12:45 over states (I in tenths, spread of 1 or 2 ticks), scored on every touch "
                "change after it. R² is 1 − Σ(y − forecast)² / Σy², so 0 is the plain mid. y is the move at the next mid "
                "change, or the mid's change over a fixed time. The weighted mid is mid + spread·(I − 1/2); g1 is the "
                "chain's forecast of the next move alone; the micro-price adds every later move.\n\n");
    std::printf("| Stock | touch changes in states | next move: weighted mid | g1 | micro-price | 1 s: weighted | micro | 10 s: weighted | micro | 60 s: weighted | micro |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps) {
        if (r.coverage < 0.5) {
            std::printf("| %s | %.0f%% | n/a | n/a | n/a | n/a | n/a | n/a | n/a | n/a | n/a |\n", r.name.c_str(), 100 * r.coverage);
            continue;
        }
        std::printf("| %s | %.0f%% | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f |\n", r.name.c_str(), 100 * r.coverage,
                    r.r2[0][0], r.r2[0][1], r.r2[0][2], r.r2[1][0], r.r2[1][2], r.r2[2][0], r.r2[2][2], r.r2[3][0], r.r2[3][2]);
    }
    std::printf("\nn/a: the spread was wider than two ticks most of the time, so few touch changes fall in the states.\n");
    for (const Report& r : reps) {
        if (r.coverage < 0.5) continue;
        std::printf("\n%s at a one tick spread, in ticks from the mid (fit on the morning):\n\n", r.name.c_str());
        std::printf("| I | 0.05 | 0.15 | 0.25 | 0.35 | 0.45 | 0.55 | 0.65 | 0.75 | 0.85 | 0.95 |\n");
        std::printf("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
        std::printf("| weighted mid |");
        for (int b = 0; b < 10; ++b) std::printf(" %+.3f |", (b + 0.5) / 10 - 0.5);
        std::printf("\n| micro-price |");
        for (int b = 0; b < 10; ++b) std::printf(" %+.3f |", r.g[size_t(b)]);
        std::printf("\n");
    }

    std::printf("\n## The simulator's order-flow forecast on this day\n\n");
    std::printf("The regression the Flow quoter uses, with the same five inputs on a one second grid: an intercept, the "
                "imbalance (bid size − ask size) / (both) at the touch, signed visible taker volume in lots decayed by %.1f and "
                "%.1f a second, and the mid's change over the last %d seconds, against the mid's change over the next %d. "
                "Fit before 12:45, scored after.\n\n",
                Params{}.fast_decay, Params{}.slow_decay, Params{}.trend_lag, Params{}.fair_horizon);
    std::printf("| Stock | R² in sample | R² out of sample | imbalance β | fast flow β | slow flow β | trend β |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|\n");
    for (const Report& r : reps)
        std::printf("| %s | %.4f | %.4f | %.4f | %.4f | %.4f | %.4f |\n", r.name.c_str(), r.flow_r2[0], r.flow_r2[1], r.flow_beta[1],
                    r.flow_beta[2], r.flow_beta[3], r.flow_beta[4]);

    if (targets) {
        FILE* t = std::fopen(targets, "w");
        if (!t) {
            std::perror(targets);
            return 1;
        }
        std::fprintf(t, "# stock spread depth mid_var takers_per_s lots_per_taker lost_by_60s behind\n");
        for (const Report& r : reps)
            std::fprintf(t, "%s %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n", r.name.c_str(), r.spread, r.depth, r.mid_var, r.takers, r.size,
                         r.lost, r.behind);
        std::fclose(t);
    }
    return 0;
}
