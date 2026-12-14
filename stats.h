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
    // gaussian elimination with partial pivoting
    std::vector<double> solve() const {
        std::vector<double> a = xtx_, b = xty_;
        for (int c = 0; c < k_; ++c) {
            int p = c;
            for (int r = c + 1; r < k_; ++r)
                if (std::abs(a[r * k_ + c]) > std::abs(a[p * k_ + c])) p = r;
            for (int j = 0; j < k_; ++j) std::swap(a[c * k_ + j], a[p * k_ + j]);
            std::swap(b[c], b[p]);
            for (int r = c + 1; r < k_; ++r) {
                double f = a[r * k_ + c] / a[c * k_ + c];
                for (int j = c; j < k_; ++j) a[r * k_ + j] -= f * a[c * k_ + j];
                b[r] -= f * b[c];
            }
        }
        std::vector<double> beta(k_);
        for (int r = k_ - 1; r >= 0; --r) {
            double s = b[r];
            for (int j = r + 1; j < k_; ++j) s -= a[r * k_ + j] * beta[j];
            beta[r] = s / a[r * k_ + r];
        }
        return beta;
    }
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
