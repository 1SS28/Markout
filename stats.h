#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

struct Summary {
    double mean = 0, sd = 0, se = 0;
    size_t n = 0;
    double lo() const { return mean - 1.96 * se; }
    double hi() const { return mean + 1.96 * se; }
};

inline Summary summarize(const std::vector<double>& x) {
    Summary s;
    s.n = x.size();
    if (s.n == 0) return s;
    for (double v : x) s.mean += v;
    s.mean /= double(s.n);
    if (s.n < 2) return s;
    double ss = 0;
    for (double v : x) ss += (v - s.mean) * (v - s.mean);
    s.sd = std::sqrt(ss / double(s.n - 1));
    s.se = s.sd / std::sqrt(double(s.n));
    return s;
}

// nearest rank on a sorted copy
inline double quantile(std::vector<double> x, double q) {
    if (x.empty()) return 0;
    std::sort(x.begin(), x.end());
    size_t i = size_t(std::ceil(q * double(x.size())));
    return x[std::min(x.size() - 1, i == 0 ? 0 : i - 1)];
}

// solves a x = b for x by gaussian elimination with partial pivoting; a is n by n and b is
// n by m, both row major
inline std::vector<double> solve(std::vector<double> a, std::vector<double> b, int n, int m) {
    for (int c = 0; c < n; ++c) {
        int p = c;
        for (int r = c + 1; r < n; ++r)
            if (std::abs(a[r * n + c]) > std::abs(a[p * n + c])) p = r;
        for (int j = 0; j < n; ++j) std::swap(a[c * n + j], a[p * n + j]);
        for (int j = 0; j < m; ++j) std::swap(b[c * m + j], b[p * m + j]);
        for (int r = c + 1; r < n; ++r) {
            double f = a[r * n + c] / a[c * n + c];
            if (f == 0) continue;
            for (int j = c; j < n; ++j) a[r * n + j] -= f * a[c * n + j];
            for (int j = 0; j < m; ++j) b[r * m + j] -= f * b[c * m + j];
        }
    }
    std::vector<double> x(size_t(n) * size_t(m));
    for (int r = n - 1; r >= 0; --r)
        for (int j = 0; j < m; ++j) {
            double s = b[r * m + j];
            for (int k = r + 1; k < n; ++k) s -= a[r * n + k] * x[size_t(k * m + j)];
            x[size_t(r * m + j)] = s / a[r * n + r];
        }
    return x;
}

// least squares through the normal equations; k is tiny here, so no qr
class Ols {
public:
    explicit Ols(int k) : k_(k), xtx_(k * k), xty_(k) {}

    void add(const double* x, double y) {
        for (int i = 0; i < k_; ++i) {
            xty_[i] += x[i] * y;
            for (int j = 0; j < k_; ++j) xtx_[i * k_ + j] += x[i] * x[j];
        }
        yy_ += y * y;
        ++n_;
    }
    void merge(const Ols& o) {
        for (int i = 0; i < k_ * k_; ++i) xtx_[i] += o.xtx_[i];
        for (int i = 0; i < k_; ++i) xty_[i] += o.xty_[i];
        yy_ += o.yy_;
        n_ += o.n_;
    }
    std::vector<double> solve() const { return ::solve(xtx_, xty_, k_, 1); }
    // share of the variance of y around its mean explained by the fit (needs an intercept column first)
    double r2(const std::vector<double>& beta) const {
        double sse = yy_;
        for (int i = 0; i < k_; ++i) {
            sse -= 2 * beta[i] * xty_[i];
            for (int j = 0; j < k_; ++j) sse += beta[i] * beta[j] * xtx_[i * k_ + j];
        }
        double mean = xty_[0] / double(n_), sst = yy_ - double(n_) * mean * mean;
        return sst > 0 ? 1 - sse / sst : 0;
    }
    size_t n() const { return n_; }

private:
    int k_;
    std::vector<double> xtx_, xty_;
    double yy_ = 0;
    size_t n_ = 0;
};
