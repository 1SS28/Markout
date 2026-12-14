// timing single book operations, shared by the benchmarks
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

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

// times op() between fenced clock reads, in ns
template <class F>
inline double timed(F&& op) {
    fence();
    auto t0 = Clock::now();
    fence();
    op();
    fence();
    auto t1 = Clock::now();
    fence();
    return std::chrono::duration<double, std::nano>(t1 - t0).count();
}

// how finely the clock ticks, and what an empty timed region costs on average
struct ClockCost {
    double tick = 1e18, overhead = 0;
};

inline ClockCost clock_cost() {
    ClockCost c;
    constexpr int R = 2000000;
    for (int i = 0; i < R; ++i) {
        double d = timed([] {});
        c.overhead += d / R;
        if (d > 0) c.tick = std::min(c.tick, d);
    }
    return c;
}

// per operation over replays. a reading over kPreempted is the thread losing its core to an
// interrupt or the scheduler, not the operation, so it is left out of that operation's mean,
// unless every reading of it is over
inline constexpr double kPreempted = 1000;

struct PerOp {
    std::vector<double> sum, all;
    std::vector<uint32_t> n;
    uint64_t dropped = 0, readings = 0;
    explicit PerOp(size_t ops) : sum(ops), all(ops), n(ops) {}
    void add(size_t i, double ns) {
        all[i] += ns;
        ++readings;
        if (ns <= kPreempted) {
            sum[i] += ns;
            ++n[i];
        } else {
            ++dropped;
        }
    }
    // less what an empty timed region costs
    double mean(size_t i, int reps, double overhead) const {
        return std::max(0.0, (n[i] ? sum[i] / n[i] : all[i] / reps) - overhead);
    }
};

inline double pct(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    size_t i = std::min(v.size() - 1, size_t(q * double(v.size())));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(i), v.end());
    return v[i];
}

inline std::string cpu() {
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

inline const char* compiler() {
#if defined(__clang__)
    return "clang " __clang_version__;
#else
    return "gcc " __VERSION__;
#endif
}
