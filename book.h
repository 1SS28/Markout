// limit order book and matching engine: price-time priority over a dense tick ladder
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <vector>

enum class Side : uint8_t { Buy, Sell };

// slot in the low 32 bits, generation in the high 32: a stale id never matches a reused slot
using OrderId = uint64_t;
inline constexpr OrderId kNoOrder = ~0ull;

struct Fill {
    OrderId maker;
    uint32_t maker_owner, taker_owner;
    int32_t px, qty;
    Side taker_side;
};

// one bit per price, plus one bit per 64-price word, so the next non-empty level
// is at most a few count-zeros away however sparse the book gets
class Ladder {
public:
    explicit Ladder(int32_t n) : lo_((n + 63) / 64), hi_((lo_.size() + 63) / 64), n_(n) {}

    void clear() {
        std::fill(lo_.begin(), lo_.end(), 0);
        std::fill(hi_.begin(), hi_.end(), 0);
    }
    void set(int32_t i) {
        lo_[i >> 6] |= 1ull << (i & 63);
        hi_[i >> 12] |= 1ull << ((i >> 6) & 63);
    }
    void reset(int32_t i) {
        uint64_t& w = lo_[i >> 6];
        w &= ~(1ull << (i & 63));
        if (!w) hi_[i >> 12] &= ~(1ull << ((i >> 6) & 63));
    }
    // lowest set index >= i, or -1
    int32_t at_or_above(int32_t i) const {
        if (i >= n_) return -1;
        if (i < 0) i = 0;
        int32_t w = i >> 6;
        if (uint64_t m = lo_[w] & (~0ull << (i & 63))) return (w << 6) + std::countr_zero(m);
        int32_t j = w + 1;
        if (j >= int32_t(lo_.size())) return -1;
        for (int32_t h = j >> 6; h < int32_t(hi_.size()); ++h) {
            uint64_t m = hi_[h];
            if (h == (j >> 6)) m &= ~0ull << (j & 63);
            if (m) {
                int32_t lw = (h << 6) + std::countr_zero(m);
                return (lw << 6) + std::countr_zero(lo_[lw]);
            }
        }
        return -1;
    }
    // highest set index <= i, or -1
    int32_t at_or_below(int32_t i) const {
        if (i < 0) return -1;
        if (i >= n_) i = n_ - 1;
        int32_t w = i >> 6;
        if (uint64_t m = lo_[w] & (~0ull >> (63 - (i & 63)))) return (w << 6) + 63 - std::countl_zero(m);
        int32_t j = w - 1;
        if (j < 0) return -1;
        for (int32_t h = j >> 6; h >= 0; --h) {
            uint64_t m = hi_[h];
            if (h == (j >> 6)) m &= ~0ull >> (63 - (j & 63));
            if (m) {
                int32_t lw = (h << 6) + 63 - std::countl_zero(m);
                return (lw << 6) + 63 - std::countl_zero(lo_[lw]);
            }
        }
        return -1;
    }

private:
    std::vector<uint64_t> lo_, hi_;
    int32_t n_;
};

class Book {
public:
    static constexpr int32_t kNoBid = -1;

    explicit Book(int32_t ticks, uint32_t reserve = 1024)
        : levels_{std::vector<Level>(ticks), std::vector<Level>(ticks)},
          bits_{Ladder(ticks), Ladder(ticks)}, ask_(ticks), ticks_(ticks) {
        pool_.reserve(reserve);
    }

    void clear() {
        for (auto& side : levels_) std::fill(side.begin(), side.end(), Level{});
        for (auto& b : bits_) b.clear();
        pool_.clear();
        free_ = kNil;
        live_ = 0;
        bid_ = kNoBid;
        ask_ = ticks_;
    }

    // matches against the far side up to px, then rests the remainder; returns its id or kNoOrder
    OrderId limit(Side s, int32_t px, int32_t qty, uint32_t owner, std::vector<Fill>& out) {
        if (px < 0 || px >= ticks_ || qty <= 0) return kNoOrder;
        qty -= match(s, px, qty, owner, out);
        return qty > 0 ? rest(s, px, qty, owner) : kNoOrder;
    }
    // immediate or cancel: trades what it can at px or better, never rests; returns qty filled
    int32_t ioc(Side s, int32_t px, int32_t qty, uint32_t owner, std::vector<Fill>& out) {
        if (px < 0 || px >= ticks_ || qty <= 0) return 0;
        return match(s, px, qty, owner, out);
    }
    int32_t market(Side s, int32_t qty, uint32_t owner, std::vector<Fill>& out) {
        if (qty <= 0) return 0;
        return match(s, s == Side::Buy ? ticks_ - 1 : 0, qty, owner, out);
    }
    bool cancel(OrderId id) {
        uint32_t i = uint32_t(id);
        if (!live(id)) return false;
        Order& o = pool_[i];
        int sd = int(o.side);
        Level& L = levels_[sd][o.px];
        if (o.prev != kNil) pool_[o.prev].next = o.next; else L.head = o.next;
        if (o.next != kNil) pool_[o.next].prev = o.prev; else L.tail = o.prev;
        L.qty -= o.qty;
        int32_t px = o.px;
        release(i);
        if (L.head == kNil) emptied(sd, px);
        return true;
    }

    bool live(OrderId id) const {
        uint32_t i = uint32_t(id);
        return i < pool_.size() && pool_[i].gen == uint32_t(id >> 32) && pool_[i].qty > 0;
    }
    int32_t qty_of(OrderId id) const { return live(id) ? pool_[uint32_t(id)].qty : 0; }
    int32_t px_of(OrderId id) const { return live(id) ? pool_[uint32_t(id)].px : -1; }
    int32_t best_bid() const { return bid_; }  // kNoBid when empty
    int32_t best_ask() const { return ask_; }  // ticks() when empty
    int32_t ticks() const { return ticks_; }
    size_t orders() const { return live_; }
    int32_t qty_at(Side s, int32_t px) const {
        return px < 0 || px >= ticks_ ? 0 : levels_[int(s)][px].qty;
    }
    // next non-empty level at or past px, moving away from the spread
    int32_t bid_at_or_below(int32_t px) const { return bits_[0].at_or_below(px); }
    int32_t ask_at_or_above(int32_t px) const {
        int32_t a = bits_[1].at_or_above(px);
        return a < 0 ? ticks_ : a;
    }
    // f(id, owner, qty) for each order at a price, front of the queue first
    template <class F>
    void each_at(Side s, int32_t px, F&& f) const {
        if (px < 0 || px >= ticks_) return;
        for (uint32_t j = levels_[int(s)][px].head; j != kNil; j = pool_[j].next) f(id_of(j), pool_[j].owner, pool_[j].qty);
    }
    // resting qty ahead of an order at its price
    int32_t ahead(OrderId id) const {
        if (!live(id)) return -1;
        const Order& o = pool_[uint32_t(id)];
        int32_t q = 0;
        for (uint32_t j = levels_[int(o.side)][o.px].head; j != uint32_t(id); j = pool_[j].next) q += pool_[j].qty;
        return q;
    }

private:
    static constexpr uint32_t kNil = ~0u;

    struct Order {
        int32_t px, qty;  // qty 0 marks a free slot
        uint32_t prev, next, gen, owner;
        Side side;
    };
    struct Level {
        uint32_t head = kNil, tail = kNil;
        int32_t qty = 0;
    };

    OrderId id_of(uint32_t i) const { return (uint64_t(pool_[i].gen) << 32) | i; }

    uint32_t alloc() {
        if (free_ != kNil) {
            uint32_t i = free_;
            free_ = pool_[i].next;
            return i;
        }
        pool_.push_back(Order{0, 0, kNil, kNil, 0, 0, Side::Buy});
        return uint32_t(pool_.size() - 1);
    }
    void release(uint32_t i) {
        Order& o = pool_[i];
        o.qty = 0;
        ++o.gen;
        o.next = free_;
        free_ = i;
        --live_;
    }

    OrderId rest(Side s, int32_t px, int32_t qty, uint32_t owner) {
        uint32_t i = alloc();
        int sd = int(s);
        Level& L = levels_[sd][px];
        Order& o = pool_[i];
        o.px = px;
        o.qty = qty;
        o.prev = L.tail;
        o.next = kNil;
        o.owner = owner;
        o.side = s;
        if (L.tail != kNil) pool_[L.tail].next = i;
        else {
            L.head = i;
            bits_[sd].set(px);
        }
        L.tail = i;
        L.qty += qty;
        ++live_;
        if (s == Side::Buy) bid_ = std::max(bid_, px);
        else ask_ = std::min(ask_, px);
        return id_of(i);
    }

    void emptied(int sd, int32_t px) {
        bits_[sd].reset(px);
        if (sd == 0 && px == bid_) bid_ = bits_[0].at_or_below(px - 1);
        if (sd == 1 && px == ask_) ask_ = ask_at_or_above(px + 1);
    }

    // walks the far side from its best price while it is within px
    int32_t match(Side s, int32_t px, int32_t qty, uint32_t owner, std::vector<Fill>& out) {
        int far = s == Side::Buy ? 1 : 0;
        int32_t done = 0;
        while (qty > 0) {
            int32_t best = far ? ask_ : bid_;
            if (far ? best > px || best >= ticks_ : best < px || best < 0) break;
            Level& L = levels_[far][best];
            while (qty > 0 && L.head != kNil) {
                uint32_t h = L.head;
                Order& o = pool_[h];
                int32_t q = std::min(qty, o.qty);
                out.push_back(Fill{id_of(h), o.owner, owner, best, q, s});
                o.qty -= q;
                L.qty -= q;
                qty -= q;
                done += q;
                if (o.qty == 0) {
                    L.head = o.next;
                    if (L.head != kNil) pool_[L.head].prev = kNil;
                    else L.tail = kNil;
                    release(h);
                }
            }
            if (L.head == kNil) emptied(far, best);
        }
        return done;
    }

    std::vector<Order> pool_;
    std::vector<Level> levels_[2];  // [0] bids, [1] asks
    Ladder bits_[2];
    uint32_t free_ = kNil;
    size_t live_ = 0;
    int32_t bid_ = kNoBid, ask_, ticks_;
};
