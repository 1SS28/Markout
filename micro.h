// stoikov's micro-price (2018): the mid the book is expected to reach once its current
// imbalance has played out, estimated as a markov chain over (imbalance, spread) states
#pragma once

#include <algorithm>
#include <vector>

#include "stats.h"

// the state index for an imbalance (bid size / both sides' size) in `buckets` equal bins and a
// spread of 1..spreads ticks, or -1 off the grid
inline int micro_state(double imbalance, int spread, int buckets, int spreads) {
    if (spread < 1 || spread > spreads || !(imbalance >= 0 && imbalance <= 1)) return -1;
    return (spread - 1) * buckets + std::min(buckets - 1, int(imbalance * buckets));
}

class MicroPrice {
public:
    // imbalance in `buckets` equal bins, spreads of 1..spreads ticks
    explicit MicroPrice(int buckets = 10, int spreads = 2)
        : nb_(buckets), ns_(spreads), n_(buckets * spreads), q_(size_t(n_ * n_)), t_(size_t(n_ * n_)), r_(size_t(n_)),
          c_(size_t(n_)), g1_(size_t(n_)), g_(size_t(n_)) {}

    int states() const { return n_; }
    int buckets() const { return nb_; }
    int spreads() const { return ns_; }

    int state(double imbalance, int spread) const { return micro_state(imbalance, spread, nb_, ns_); }

    // one observed step from state x to y with the mid moving dm ticks, and its mirror image
    // (imbalance flipped, move negated), so the chain has no drift and the sum below converges
    void add(int x, int y, double dm) {
        add_one(x, y, dm);
        add_one(mirror(x), mirror(y), -dm);
    }

    // counts are whole numbers (and moves halves), so merging is exact in any order
    void merge(const MicroPrice& o) {
        for (size_t i = 0; i < q_.size(); ++i) {
            q_[i] += o.q_[i];
            t_[i] += o.t_[i];
        }
        for (size_t i = 0; i < r_.size(); ++i) {
            r_[i] += o.r_[i];
            c_[i] += o.c_[i];
        }
    }

    // g1 = (1 - Q)^-1 R is the expected move at the next mid change, B = (1 - Q)^-1 T maps the
    // state just after one change to the next, and the micro-price adjustment sums g1 + B g1 + ...
    void solve(int terms = 6) {
        std::vector<double> a(size_t(n_ * n_)), rhs(size_t(n_ * (n_ + 1)));
        for (int x = 0; x < n_; ++x) {
            double c = std::max(c_[size_t(x)], 1.0);
            for (int y = 0; y < n_; ++y) {
                a[size_t(x * n_ + y)] = (x == y) - q_[size_t(x * n_ + y)] / c;
                rhs[size_t(x * (n_ + 1) + y)] = t_[size_t(x * n_ + y)] / c;
            }
            rhs[size_t(x * (n_ + 1) + n_)] = r_[size_t(x)] / c;
        }
        std::vector<double> sol = ::solve(a, rhs, n_, n_ + 1);
        for (int x = 0; x < n_; ++x) g1_[size_t(x)] = sol[size_t(x * (n_ + 1) + n_)];
        std::vector<double> gi = g1_, next(static_cast<size_t>(n_));
        g_ = g1_;
        for (int k = 1; k < terms; ++k) {
            for (int x = 0; x < n_; ++x) {
                double s = 0;
                for (int y = 0; y < n_; ++y) s += sol[size_t(x * (n_ + 1) + y)] * gi[size_t(y)];
                next[size_t(x)] = s;
            }
            gi.swap(next);
            for (int x = 0; x < n_; ++x) g_[size_t(x)] += gi[size_t(x)];
        }
    }

    double g1(int x) const { return g1_[size_t(x)]; }  // expected move at the next mid change
    double g(int x) const { return g_[size_t(x)]; }    // micro-price minus mid
    double count(int x) const { return c_[size_t(x)] / 2; }  // observations from x, mirrors excluded

private:
    int mirror(int x) const { return x - x % nb_ + (nb_ - 1 - x % nb_); }

    void add_one(int x, int y, double dm) {
        c_[size_t(x)] += 1;
        if (dm == 0) q_[size_t(x * n_ + y)] += 1;
        else {
            t_[size_t(x * n_ + y)] += 1;
            r_[size_t(x)] += dm;
        }
    }

    int nb_, ns_, n_;
    std::vector<double> q_, t_, r_, c_;  // counts; divided by c_ when solving
    std::vector<double> g1_, g_;
};
