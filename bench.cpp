// matching engine latency on a synthetic order stream
//   ./bench [messages] [replays] [seed]
//
// the stream is replayed several times into a fresh book and each message is timed every time.
// one clock read on apple silicon is 41.7 ns, coarser than most messages, but a replay is
// deterministic, so averaging a message over replays resolves it below one tick.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#include "book.h"
#include "rng.h"

namespace {

using Clock = std::chrono::steady_clock;

// keeps the timed op from overlapping the clock reads in the out-of-order core
inline void fence() {
#if defined(__aarch64__)
    asm volatile("isb" ::: "memory");
#elif defined(__x86_64__)
    asm volatile("lfence" ::: "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

enum Kind : uint8_t { kAdd, kCancel, kMarket };

// random draws fixed up front; what each becomes depends on the book, which is deterministic
struct Msg {
    double u, v;  // kind and cancel target
    int32_t off, qty;
    Side side;
    bool cross;   // an aggressive limit that trades, then rests what is left
};

struct Stream {
    std::vector<Msg> msgs;
    int32_t ticks;
};

Stream make_stream(size_t n, uint64_t seed) {
    Rng r(seed);
    Stream s{{}, 1 << 16};
    s.msgs.resize(n);
    for (Msg& m : s.msgs) {
        m.u = r.uniform();
        m.v = r.uniform();
        m.side = r.coin(0.5) ? Side::Buy : Side::Sell;
        m.cross = r.coin(0.03);
        m.off = r.geometric(0.15);
        m.qty = 1 + r.geometric(0.4);
    }
    return s;
}

constexpr double kMarketShare = 0.05;
constexpr double kTarget = 5000;  // resting orders the cancel rate pulls toward

// runs the stream once; fn(i, kind, op) does the op and may time it
template <class F>
size_t replay(const Stream& s, Book& book, std::vector<OrderId>& live, std::vector<uint32_t>& pos,
              std::vector<Fill>& fills, std::vector<Kind>* kinds, F&& fn) {
    book.clear();
    live.clear();
    size_t trades = 0;
    double mid = s.ticks / 2;
    auto drop = [&](OrderId id) {
        uint32_t at = pos[uint32_t(id)];
        pos[uint32_t(live.back())] = at;
        live[at] = live.back();
        live.pop_back();
    };
    for (size_t i = 0; i < s.msgs.size(); ++i) {
        const Msg& m = s.msgs[i];
        double n = double(live.size());
        Kind k = m.u < kMarketShare ? kMarket
                 : (m.u - kMarketShare) / (1 - kMarketShare) < n / (n + kTarget) && n > 0 ? kCancel
                                                                                          : kAdd;
        if (kinds) (*kinds)[i] = k;
        fills.clear();
        OrderId rested = kNoOrder;
        if (k == kCancel) {
            OrderId id = live[size_t(m.v * n)];
            fn(i, [&] { book.cancel(id); });
            drop(id);
        } else if (k == kMarket) {
            fn(i, [&] { book.market(m.side, m.qty, 2, fills); });
        } else {
            int32_t b = book.best_bid(), a = book.best_ask();
            if (b >= 0 && a < s.ticks) mid = 0.5 * (a + b);
            int32_t px;
            if (m.side == Side::Buy) px = m.cross ? (a < s.ticks ? a : int32_t(mid)) + m.off % 3 : (a < s.ticks ? a : int32_t(mid) + 1) - 1 - m.off;
            else px = m.cross ? (b >= 0 ? b : int32_t(mid)) - m.off % 3 : (b >= 0 ? b : int32_t(mid) - 1) + 1 + m.off;
            px = std::clamp(px, 0, s.ticks - 1);
            fn(i, [&] { rested = book.limit(m.side, px, m.qty, 1, fills); });
        }
        trades += fills.size();
        for (const Fill& f : fills)
            if (!book.live(f.maker)) drop(f.maker);
        if (rested != kNoOrder) {
            if (pos.size() <= uint32_t(rested)) pos.resize(size_t(uint32_t(rested)) + 1);
            pos[uint32_t(rested)] = uint32_t(live.size());
            live.push_back(rested);
        }
    }
    return trades;
}

double pct(std::vector<double> v, double q) {
    size_t i = std::min(v.size() - 1, size_t(q * double(v.size())));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(i), v.end());
    return v[i];
}

std::string cpu() {
#if defined(__APPLE__)
    char b[256];
    size_t n = sizeof b;
    if (sysctlbyname("machdep.cpu.brand_string", b, &n, nullptr, 0) == 0) return b;
#else
    if (FILE* f = std::fopen("/proc/cpuinfo", "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f))
            if (std::string l = line; l.rfind("model name", 0) == 0) {
                std::fclose(f);
                std::string v = l.substr(l.find(':') + 2);
                if (!v.empty() && v.back() == '\n') v.pop_back();
                return v;
            }
        std::fclose(f);
    }
#endif
    return "unknown cpu";
}

}  // namespace

int main(int argc, char** argv) {
    size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 4000000;
    int reps = argc > 2 ? std::atoi(argv[2]) : 32;
    uint64_t seed = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1;
    if (n < 1000 || reps < 1) {
        std::fprintf(stderr, "usage: bench [messages >= 1000] [replays >= 1] [seed]\n");
        return 1;
    }

    Stream s = make_stream(n, seed);
    Book book(s.ticks, 1 << 16);
    std::vector<OrderId> live;
    std::vector<uint32_t> pos(1 << 16);
    std::vector<Fill> fills;
    fills.reserve(256);
    std::vector<Kind> kinds(n);

    // the clock: how fine it ticks, and what an empty timed region costs on average
    double tick = 1e18, overhead = 0;
    {
        constexpr int R = 2000000;
        for (int i = 0; i < R; ++i) {
            fence();
            auto a = Clock::now();
            fence();
            fence();
            auto b = Clock::now();
            fence();
            double d = std::chrono::duration<double, std::nano>(b - a).count();
            overhead += d / R;
            if (d > 0) tick = std::min(tick, d);
        }
    }

    // untimed passes: warm up, then wall clock throughput including the replay harness
    double resting = 0;
    size_t trades = replay(s, book, live, pos, fills, &kinds, [&](size_t, auto&& op) {
        op();
        resting += double(book.orders()) / double(n);
    });
    std::vector<double> walls;
    for (int r = 0; r < 5; ++r) {
        auto t0 = Clock::now();
        replay(s, book, live, pos, fills, nullptr, [](size_t, auto&& op) { op(); });
        walls.push_back(std::chrono::duration<double>(Clock::now() - t0).count());
    }
    std::sort(walls.begin(), walls.end());
    double wall = walls[walls.size() / 2];

    // timed passes
    std::vector<double> sum(n, 0);
    std::vector<uint32_t> hist(100001, 0);  // single reads, 1 ns buckets, last one catches the rest
    for (int r = 0; r < reps; ++r) {
        replay(s, book, live, pos, fills, nullptr, [&](size_t i, auto&& op) {
            fence();
            auto t0 = Clock::now();
            fence();
            op();
            fence();
            auto t1 = Clock::now();
            fence();
            double d = std::chrono::duration<double, std::nano>(t1 - t0).count();
            sum[i] += d;
            ++hist[std::min<size_t>(hist.size() - 1, size_t(d))];
        });
    }
    std::vector<double> lat(n), by[3];
    for (size_t i = 0; i < n; ++i) {
        lat[i] = std::max(0.0, sum[i] / reps - overhead);
        by[kinds[i]].push_back(lat[i]);
    }
    auto raw = [&](double q) {
        uint64_t total = uint64_t(n) * uint64_t(reps), want = uint64_t(q * double(total)), seen = 0;
        for (size_t b = 0; b < hist.size(); ++b)
            if ((seen += hist[b]) > want) return double(b);
        return double(hist.size() - 1);
    };
    double mean = 0;
    for (double x : lat) mean += x / double(n);

    std::printf("# Matching engine benchmark\n\n");
    std::printf("Generated by `./bench %zu %d %llu` on %s, built with %s.\n\n", n, reps, (unsigned long long)seed, cpu().c_str(),
#if defined(__clang__)
                "clang " __clang_version__
#else
                "gcc " __VERSION__
#endif
    );
    std::printf("The stream is %zu messages: %.1f%% limit orders (3%% of them priced to trade), %.1f%% cancels and %.1f%% market orders, "
                "with the cancel rate holding the book at %.0f resting orders on average. It produced %zu fills per pass.\n\n",
                n, 100.0 * double(std::count(kinds.begin(), kinds.end(), kAdd)) / double(n),
                100.0 * double(std::count(kinds.begin(), kinds.end(), kCancel)) / double(n),
                100.0 * double(std::count(kinds.begin(), kinds.end(), kMarket)) / double(n), resting, trades);
    std::printf("## Throughput\n\n");
    std::printf("%.1f million messages a second (median of 5 untimed passes, %.0f ms each, the replay harness included).\n\n",
                double(n) / wall / 1e6, wall * 1e3);
    std::printf("## Latency per message\n\n");
    std::printf("Each message is timed in each of %d replays, averaged, and the clock's own cost (%.1f ns per timed region) is subtracted. "
                "The clock ticks every %.1f ns, so single reads only resolve the tail.\n\n", reps, overhead, tick);
    std::printf("| Messages | count | mean | p50 | p90 | p99 | p99.9 |\n");
    std::printf("|---|---:|---:|---:|---:|---:|---:|\n");
    auto row = [&](const char* name, const std::vector<double>& v) {
        if (v.empty()) return;
        double m = 0;
        for (double x : v) m += x / double(v.size());
        std::printf("| %s | %zu | %.1f ns | %.1f ns | %.1f ns | %.1f ns | %.1f ns |\n", name, v.size(), m, pct(v, 0.5), pct(v, 0.9),
                    pct(v, 0.99), pct(v, 0.999));
    };
    row("all", lat);
    row("limit", by[kAdd]);
    row("cancel", by[kCancel]);
    row("market", by[kMarket]);
    std::printf("\nSingle reads, every replay pooled, clock cost included: p50 %.0f ns, p99 %.0f ns, p99.9 %.0f ns, p99.99 %.0f ns. "
                "These carry scheduler and interrupt noise that averaging removes.\n",
                raw(0.5), raw(0.99), raw(0.999), raw(0.9999));
    std::fprintf(stderr, "mean %.1f ns/message\n", mean);
    return 0;
}
