// deterministic random streams: xoshiro256** seeded through splitmix64
#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>

inline uint64_t splitmix64(uint64_t& x) {
    uint64_t z = (x += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

// one seed per (run, day, stream), so each random process keeps its own stream
inline uint64_t seed_of(uint64_t a, uint64_t b, uint64_t c) {
    uint64_t x = a;
    x = splitmix64(x) ^ b;
    x = splitmix64(x) ^ c;
    return splitmix64(x);
}

// std:: distributions differ between libc++ and libstdc++, so the samplers are written out
class Rng {
public:
    explicit Rng(uint64_t seed) {
        for (auto& v : s_) v = splitmix64(seed);
    }

    uint64_t next() {
        uint64_t r = rotl(s_[1] * 5, 7) * 9, t = s_[1] << 17;
        s_[2] ^= s_[0];
        s_[3] ^= s_[1];
        s_[1] ^= s_[2];
        s_[0] ^= s_[3];
        s_[2] ^= t;
        s_[3] = rotl(s_[3], 45);
        return r;
    }
    double uniform() { return double(next() >> 11) * 0x1.0p-53; }           // [0, 1)
    double open() { return (double(next() >> 11) + 0.5) * 0x1.0p-53; }      // (0, 1)
    bool coin(double p) { return uniform() < p; }
    int32_t below(int32_t n) { return int32_t(((next() >> 32) * uint64_t(n)) >> 32); }
    // box-muller, keeping one of the pair so every call costs exactly two draws
    double normal() {
        double r = std::sqrt(-2 * std::log(open()));
        return r * std::cos(2 * std::numbers::pi * uniform());
    }
    // knuth's product of uniforms; fine for the small rates used here
    int poisson(double lambda) {
        double limit = std::exp(-lambda), p = uniform();
        int k = 0;
        while (p > limit) {
            p *= uniform();
            ++k;
        }
        return k;
    }
    // failures before the first success: P(k) = (1-p)^k p
    int geometric(double p) {
        if (p >= 1) return 0;
        return int(std::log(open()) / std::log1p(-p));
    }

private:
    static uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
    uint64_t s_[4];
};
