#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <set>
#include <vector>

#include "book.h"
#include "feed.h"
#include "itch.h"
#include "micro.h"
#include "rng.h"
#include "sim.h"
#include "stats.h"

static int failed = 0, passed = 0;

#define CHECK(c)                                                       \
    do {                                                               \
        if (c) ++passed;                                               \
        else {                                                         \
            ++failed;                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);   \
        }                                                              \
    } while (0)
#define NEAR(a, b, tol) CHECK(std::abs(double(a) - double(b)) <= (tol))

static void test_rng() {
    uint64_t x = 0;
    CHECK(splitmix64(x) == 0xe220a8397b1dcdafull);  // the reference implementation's first output from 0
    Rng a(42), b(42), c(43);
    bool same = true, differ = false;
    for (int i = 0; i < 1000; ++i) {
        uint64_t va = a.next();
        same &= va == b.next();
        differ |= va != c.next();
    }
    CHECK(same);
    CHECK(differ);

    // sample moments within five standard errors
    Rng r(7);
    const int n = 1000000;
    double sp = 0, sp2 = 0, sg = 0, sn = 0, sn2 = 0, umin = 1, umax = 0;
    for (int i = 0; i < n; ++i) {
        int k = r.poisson(0.3);
        sp += k;
        sp2 += k * k;
        sg += r.geometric(0.35);
        double z = r.normal();
        sn += z;
        sn2 += z * z;
        double u = r.uniform();
        umin = std::min(umin, u);
        umax = std::max(umax, u);
    }
    double mp = sp / n;
    NEAR(mp, 0.3, 5 * std::sqrt(0.3 / n));
    NEAR(sp2 / n - mp * mp, 0.3, 0.005);
    NEAR(sg / n, 0.65 / 0.35, 5 * std::sqrt(0.65) / 0.35 / std::sqrt(n));
    NEAR(sn / n, 0, 5 / std::sqrt(n));
    NEAR(sn2 / n, 1, 0.01);
    CHECK(umin >= 0 && umax < 1);
}

static void test_ladder() {
    Rng r(3);
    bool up_ok = true, down_ok = true;
    for (int trial = 0; trial < 400; ++trial) {
        // small dense ladders, and sparse ones past 262,144 prices so the top level has several words
        int32_t n = trial % 2 ? 1 + r.below(20000) : 1 + r.below(3000000);
        Ladder lad(n);
        std::set<int32_t> on;
        int k = r.below(trial % 2 ? 200 : 12);
        for (int i = 0; i < k; ++i) {
            int32_t at = r.below(n);
            lad.set(at);
            on.insert(at);
        }
        for (int i = 0; i < k / 2; ++i) {
            int32_t at = on.empty() || r.below(2) ? r.below(n) : *std::next(on.begin(), r.below(int32_t(on.size())));
            lad.reset(at);
            on.erase(at);
        }
        for (int q = 0; q < 50; ++q) {
            int32_t i = r.below(n + 2) - 1;
            auto a = on.lower_bound(std::max(0, i));
            auto b = on.upper_bound(std::min(n - 1, i));
            up_ok &= lad.at_or_above(i) == (a == on.end() ? -1 : *a);
            down_ok &= lad.at_or_below(i) == (b == on.begin() ? -1 : *std::prev(b));
        }
    }
    CHECK(up_ok);
    CHECK(down_ok);
}

static void test_book_basics() {
    std::vector<Fill> f;
    Book b(1000);
    CHECK(b.best_bid() == Book::kNoBid && b.best_ask() == 1000);

    // price then time: the better price trades first, then the older order at a price
    OrderId a1 = b.limit(Side::Sell, 101, 2, 1, f);
    OrderId a2 = b.limit(Side::Sell, 100, 2, 2, f);
    OrderId a3 = b.limit(Side::Sell, 100, 2, 3, f);
    CHECK(f.empty() && b.best_ask() == 100 && b.qty_at(Side::Sell, 100) == 4);
    CHECK(b.ahead(a3) == 2 && b.ahead(a2) == 0);
    CHECK(b.market(Side::Buy, 3, 9, f) == 3);
    CHECK(f.size() == 2);
    CHECK(f[0].maker == a2 && f[0].px == 100 && f[0].qty == 2 && f[0].maker_owner == 2 && f[0].taker_owner == 9);
    CHECK(f[1].maker == a3 && f[1].qty == 1 && f[1].taker_side == Side::Buy);
    CHECK(!b.live(a2) && b.live(a3) && b.qty_of(a3) == 1);

    // a limit that crosses trades through levels at the resting prices, then rests the rest
    f.clear();
    OrderId bid = b.limit(Side::Buy, 102, 6, 4, f);
    CHECK(f.size() == 2 && f[0].px == 100 && f[0].qty == 1 && f[1].px == 101 && f[1].qty == 2);
    CHECK(b.live(bid) && b.qty_of(bid) == 3 && b.best_bid() == 102 && b.best_ask() == 1000);
    CHECK(!b.live(a1) && b.orders() == 1);

    // ioc never rests
    f.clear();
    CHECK(b.ioc(Side::Sell, 103, 5, 5, f) == 0 && f.empty() && b.best_ask() == 1000);
    CHECK(b.ioc(Side::Sell, 102, 5, 5, f) == 3 && b.best_bid() == Book::kNoBid && b.orders() == 0);

    // cancel from the middle of a queue keeps the others in order
    f.clear();
    OrderId q1 = b.limit(Side::Buy, 50, 1, 1, f), q2 = b.limit(Side::Buy, 50, 1, 2, f), q3 = b.limit(Side::Buy, 50, 1, 3, f);
    CHECK(b.cancel(q2) && !b.cancel(q2));
    CHECK(b.ahead(q3) == 1);
    b.market(Side::Sell, 2, 9, f);
    CHECK(f.size() == 2 && f[0].maker == q1 && f[1].maker == q3);

    // a freed slot is reused under a new generation, so the old id stays dead
    f.clear();
    OrderId r1 = b.limit(Side::Buy, 60, 1, 1, f);
    CHECK(b.cancel(r1));
    OrderId r2 = b.limit(Side::Buy, 60, 1, 1, f);
    CHECK(uint32_t(r1) == uint32_t(r2) && r1 != r2);
    CHECK(!b.live(r1) && !b.cancel(r1) && b.live(r2));

    // best prices recover across wide gaps, which exercises the summary bits
    b.clear();
    b.limit(Side::Buy, 5, 1, 1, f);
    OrderId top = b.limit(Side::Buy, 900, 1, 1, f);
    b.limit(Side::Sell, 995, 1, 1, f);
    OrderId low = b.limit(Side::Sell, 910, 1, 1, f);
    CHECK(b.best_bid() == 900 && b.best_ask() == 910);
    b.cancel(top);
    b.cancel(low);
    CHECK(b.best_bid() == 5 && b.best_ask() == 995);
    CHECK(b.bid_at_or_below(4) == Book::kNoBid && b.ask_at_or_above(996) == 1000);

    // bad input is refused
    CHECK(b.limit(Side::Buy, -1, 1, 1, f) == kNoOrder && b.limit(Side::Buy, 1000, 1, 1, f) == kNoOrder);
    CHECK(b.limit(Side::Buy, 10, 0, 1, f) == kNoOrder && b.market(Side::Buy, 0, 1, f) == 0);
}

// a slow book that is obviously right, to check the fast one against
struct RefBook {
    struct O {
        OrderId id;
        int32_t qty;
        uint32_t owner;
    };
    std::map<int32_t, std::deque<O>> side[2];

    int32_t best(int s) const {
        if (side[s].empty()) return s == 0 ? Book::kNoBid : -2;
        return s == 0 ? side[0].rbegin()->first : side[1].begin()->first;
    }
    void match(Side s, int32_t px, int32_t& qty, uint32_t owner, std::vector<Fill>& out) {
        int far = s == Side::Buy ? 1 : 0;
        auto& book = side[far];
        while (qty > 0 && !book.empty()) {
            auto it = far ? book.begin() : std::prev(book.end());
            if (far ? it->first > px : it->first < px) break;
            auto& q = it->second;
            while (qty > 0 && !q.empty()) {
                int32_t t = std::min(qty, q.front().qty);
                out.push_back(Fill{q.front().id, q.front().owner, owner, it->first, t, s});
                qty -= t;
                if ((q.front().qty -= t) == 0) q.pop_front();
            }
            if (q.empty()) book.erase(it);
        }
    }
    void rest(Side s, int32_t px, int32_t qty, uint32_t owner, OrderId id) { side[int(s)][px].push_back(O{id, qty, owner}); }
    bool cancel(OrderId id) {
        for (auto& sd : side)
            for (auto it = sd.begin(); it != sd.end(); ++it)
                for (auto o = it->second.begin(); o != it->second.end(); ++o)
                    if (o->id == id) {
                        it->second.erase(o);
                        if (it->second.empty()) sd.erase(it);
                        return true;
                    }
        return false;
    }
    bool reduce(OrderId id, int32_t qty) {
        for (auto& sd : side)
            for (auto it = sd.begin(); it != sd.end(); ++it)
                for (auto o = it->second.begin(); o != it->second.end(); ++o)
                    if (o->id == id) {
                        if ((o->qty -= qty) <= 0) {
                            it->second.erase(o);
                            if (it->second.empty()) sd.erase(it);
                        }
                        return true;
                    }
        return false;
    }
    OrderId front(int s, int32_t px) const {
        auto it = side[s].find(px);
        return it == side[s].end() ? kNoOrder : it->second.front().id;
    }
    int32_t qty_at(int s, int32_t px) const {
        auto it = side[s].find(px);
        if (it == side[s].end()) return 0;
        int32_t q = 0;
        for (const O& o : it->second) q += o.qty;
        return q;
    }
};

static bool same(const std::vector<Fill>& a, const std::vector<Fill>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].maker != b[i].maker || a[i].px != b[i].px || a[i].qty != b[i].qty || a[i].maker_owner != b[i].maker_owner)
            return false;
    return true;
}

static void test_book_against_reference() {
    const int32_t T = 256;
    Book b(T, 16);
    RefBook ref;
    Rng r(11);
    std::vector<OrderId> ids;
    std::vector<Fill> f, g;
    bool fills_ok = true, tops_ok = true, depth_ok = true, uncrossed = true, cancels_ok = true, fronts_ok = true;
    for (int step = 0; step < 200000; ++step) {
        f.clear();
        g.clear();
        int op = r.below(11);
        Side s = r.coin(0.5) ? Side::Buy : Side::Sell;
        int32_t px = 100 + r.below(56) - 28, qty = 1 + r.below(5);
        uint32_t owner = uint32_t(r.below(4));
        if (op < 5) {
            OrderId id = b.limit(s, px, qty, owner, f);
            int32_t left = qty;
            ref.match(s, px, left, owner, g);
            if (left > 0) ref.rest(s, px, left, owner, id);
            if (id != kNoOrder) ids.push_back(id);
        } else if (op < 8 && !ids.empty()) {
            size_t i = size_t(r.below(int32_t(ids.size())));
            OrderId id = ids[i];
            cancels_ok &= b.cancel(id) == ref.cancel(id);
            ids[i] = ids.back();
            ids.pop_back();
        } else if (op < 9) {
            b.market(s, qty, owner, f);
            ref.match(s, s == Side::Buy ? T - 1 : 0, qty, owner, g);
        } else if (op < 10) {
            b.ioc(s, px, qty, owner, f);
            ref.match(s, px, qty, owner, g);
        } else if (!ids.empty()) {
            // a partial cancel keeps the order's place; taking all of it removes it
            OrderId id = ids[size_t(r.below(int32_t(ids.size())))];
            int32_t take = 1 + r.below(3);
            cancels_ok &= b.reduce(id, take) == ref.reduce(id, take);
        }
        fills_ok &= same(f, g);
        int32_t ra = ref.best(1);
        tops_ok &= b.best_bid() == ref.best(0) && b.best_ask() == (ra == -2 ? T : ra);
        uncrossed &= b.best_bid() < b.best_ask();
        if (step % 97 == 0)
            for (int32_t p = 60; p < 140; ++p) {
                depth_ok &= b.qty_at(Side::Buy, p) == ref.qty_at(0, p) && b.qty_at(Side::Sell, p) == ref.qty_at(1, p);
                fronts_ok &= b.front(Side::Buy, p) == ref.front(0, p) && b.front(Side::Sell, p) == ref.front(1, p);
            }
    }
    CHECK(fills_ok);
    CHECK(fronts_ok);
    CHECK(tops_ok);
    CHECK(depth_ok);
    CHECK(uncrossed);
    CHECK(cancels_ok);
}

static void test_ols_and_stats() {
    Ols o(3);
    Rng r(5);
    for (int i = 0; i < 1000; ++i) {
        double x[3] = {1, r.normal(), r.normal()};
        o.add(x, 2 - 3 * x[1] + 0.5 * x[2]);
    }
    std::vector<double> b = o.solve();
    NEAR(b[0], 2, 1e-9);
    NEAR(b[1], -3, 1e-9);
    NEAR(b[2], 0.5, 1e-9);
    NEAR(o.r2(b), 1, 1e-9);

    Summary s = summarize({1, 2, 3, 4});
    NEAR(s.mean, 2.5, 1e-12);
    NEAR(s.sd, std::sqrt(5.0 / 3), 1e-12);
    CHECK(quantile({5, 1, 4, 2, 3}, 0.5) == 3);
}

// itch messages built by hand, big endian, to the 5.0 spec's layouts
static void be(std::vector<uint8_t>& v, uint64_t x, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) v.push_back(uint8_t(x >> (8 * i)));
}
static std::vector<uint8_t> head(char type, uint64_t ns) {
    std::vector<uint8_t> v{uint8_t(type)};
    be(v, 7, 2);  // stock locate
    be(v, 0, 2);  // tracking number
    be(v, ns, 6);
    return v;
}
static void sym(std::vector<uint8_t>& v) {
    for (char c : std::string("TEST    ")) v.push_back(uint8_t(c));
}

struct Feedtape {
    std::vector<uint8_t> bytes;
    uint64_t ns = 1000;
    void put(const std::vector<uint8_t>& m) {
        be(bytes, m.size(), 2);
        bytes.insert(bytes.end(), m.begin(), m.end());
        ns += 10;
    }
    void add(uint64_t ref, char side, uint32_t shares, uint32_t price) {
        auto m = head('A', ns);
        be(m, ref, 8);
        m.push_back(uint8_t(side));
        be(m, shares, 4);
        sym(m);
        be(m, price, 4);
        put(m);
    }
    void exec(uint64_t ref, uint32_t shares) {
        auto m = head('E', ns);
        be(m, ref, 8);
        be(m, shares, 4);
        be(m, 99, 8);
        put(m);
    }
    void exec_at(uint64_t ref, uint32_t shares, char printable, uint32_t price) {
        auto m = head('C', ns);
        be(m, ref, 8);
        be(m, shares, 4);
        be(m, 99, 8);
        m.push_back(uint8_t(printable));
        be(m, price, 4);
        put(m);
    }
    void cancel(uint64_t ref, uint32_t shares) {
        auto m = head('X', ns);
        be(m, ref, 8);
        be(m, shares, 4);
        put(m);
    }
    void del(uint64_t ref) {
        auto m = head('D', ns);
        be(m, ref, 8);
        put(m);
    }
    void replace(uint64_t ref, uint64_t to, uint32_t shares, uint32_t price) {
        auto m = head('U', ns);
        be(m, ref, 8);
        be(m, to, 8);
        be(m, shares, 4);
        be(m, price, 4);
        put(m);
    }
    void hidden(uint32_t shares, uint32_t price) {
        auto m = head('P', ns);
        be(m, 0, 8);
        m.push_back('B');
        be(m, shares, 4);
        sym(m);
        be(m, price, 4);
        be(m, 99, 8);
        put(m);
    }
    void cross(uint64_t shares, uint32_t price) {
        auto m = head('Q', ns);
        be(m, shares, 8);
        sym(m);
        be(m, price, 4);
        be(m, 99, 8);
        m.push_back('C');
        put(m);
    }
};

static void test_itch() {
    Feedtape t;
    t.add(42, 'S', 300, 1234500);
    t.replace(42, 43, 200, 1234600);
    t.exec_at(43, 50, 'Y', 1234700);
    t.cross(1000000, 1234800);
    std::vector<itch::Msg> got;
    size_t n;
    bool lengths = true;
    for (itch::Reader r{t.bytes.data(), t.bytes.data() + t.bytes.size()}; const uint8_t* p = r.next(n);) {
        itch::Msg m;
        lengths &= n == itch::length(char(p[0])) && itch::decode(p, n, m);
        got.push_back(m);
    }
    CHECK(lengths && got.size() == 4);
    CHECK(got[0].type == 'A' && got[0].locate == 7 && got[0].ns == 1000 && got[0].ref == 42 && got[0].side == 'S' &&
          got[0].shares == 300 && got[0].price == 1234500);
    CHECK(got[1].type == 'U' && got[1].ref == 42 && got[1].new_ref == 43 && got[1].shares == 200 && got[1].price == 1234600);
    CHECK(got[2].type == 'C' && got[2].ref == 43 && got[2].shares == 50 && got[2].code == 'Y' && got[2].price == 1234700);
    CHECK(got[3].type == 'Q' && got[3].shares == 1000000 && got[3].price == 1234800);
    CHECK(itch::stock(reinterpret_cast<const uint8_t*>("AAPL    ")) == "AAPL");

    // a frame cut short ends the walk instead of reading past the buffer
    itch::Reader cut{t.bytes.data(), t.bytes.data() + t.bytes.size() - 1};
    int whole = 0;
    while (cut.next(n)) ++whole;
    CHECK(whole == 3);
}

static void test_feed() {
    Feedtape t;
    t.add(1, 'B', 100, 50000);  // $5.00, tick 500
    t.add(2, 'B', 200, 50000);
    t.add(3, 'S', 100, 50100);
    t.exec(1, 50);       // the front of the queue: through the engine's matching
    t.exec(2, 100);      // behind order 1: nasdaq said so, so it goes to order 2
    t.cancel(1, 50);     // the rest of order 1
    t.add(4, 'B', 100, 50000);
    t.replace(2, 5, 300, 50000);  // to the back, behind order 4
    t.exec(4, 100);
    t.exec(5, 300);
    t.del(99);           // never added
    t.add(6, 'S', 100, 200000);  // $20.00, past a 1000 tick ladder
    t.del(6);
    t.exec_at(3, 100, 'N', 50200);
    t.hidden(500, 50050);
    t.cross(1000, 50100);

    Feed f(1000);
    std::vector<Op> ops;
    f.ops = &ops;
    std::vector<Event> ev;
    std::vector<int32_t> bid_qty;
    size_t n;
    itch::Msg m;
    for (itch::Reader r{t.bytes.data(), t.bytes.data() + t.bytes.size()}; const uint8_t* p = r.next(n);) {
        itch::decode(p, n, m);
        ev.push_back(f.apply(m));
        bid_qty.push_back(f.book.qty_at(Side::Buy, 500));
    }
    const FeedChecks& c = f.checks;
    CHECK(c.adds == 5 && c.executions == 4 && c.in_line == 3);
    CHECK(c.unknown == 1 && c.off_ladder == 1 && c.with_price == 1 && c.hidden == 1 && c.crosses == 1);
    CHECK(bid_qty[3] == 250 && bid_qty[4] == 150 && bid_qty[5] == 100 && bid_qty[7] == 400 && bid_qty[9] == 0);
    CHECK(ev[3].kind == Event::Trade && ev[3].px == 500 && ev[3].shares == 50 && ev[3].sgn == 1);
    CHECK(ev[13].kind == Event::Cross && ev[14].kind == Event::Trade && ev[14].sgn == 0 && ev[14].px == 500.5);
    CHECK(f.book.orders() == 0 && f.book.best_bid() == Book::kNoBid && f.book.best_ask() == f.book.ticks());

    // the recorded operations rebuild the same book on their own
    Book b(1000);
    std::vector<Fill> fl;
    bool live = true;
    for (const Op& o : ops) {
        if (o.kind != Op::Add && o.kind != Op::Execute) live &= b.live(o.id);
        switch (o.kind) {
        case Op::Add: b.limit(o.side, o.px, o.qty, 0, fl); break;
        case Op::Delete: b.cancel(o.id); break;
        case Op::Reduce: b.reduce(o.id, o.qty); break;
        case Op::Execute: b.ioc(o.side, o.px, o.qty, 0, fl); break;
        case Op::Replace:
            b.cancel(o.id);
            b.limit(o.side, o.px, o.qty, 0, fl);
            break;
        }
    }
    CHECK(live && b.orders() == 0 && ops.size() == 11);
}

static void test_micro() {
    // two imbalance states, one spread. from the heavy bid side: 6 steps with no move, 3 up a
    // tick landing light, 1 down a tick staying heavy; the mirror images come for free
    MicroPrice mp(2, 1);
    int lo = mp.state(0.2, 1), hi = mp.state(0.8, 1);
    CHECK(lo == 0 && hi == 1 && mp.state(0.5, 3) == -1);
    for (int i = 0; i < 6; ++i) mp.add(hi, hi, 0);
    for (int i = 0; i < 3; ++i) mp.add(hi, lo, 1);
    mp.add(hi, hi, -1);
    mp.solve(6);
    // g1 = r / (1 - Q) = 0.2 / 0.4; B sends a move to the other state with odds 3:1, so each
    // later term is -1/2 the one before
    NEAR(mp.g1(hi), 0.5, 1e-12);
    NEAR(mp.g1(lo), -0.5, 1e-12);
    NEAR(mp.g(hi), 0.5 - 0.25 + 0.125 - 0.0625 + 0.03125 - 0.015625, 1e-12);
    mp.solve(80);
    NEAR(mp.g(hi), 1.0 / 3, 1e-12);
    NEAR(mp.g(lo), -1.0 / 3, 1e-12);

    MicroPrice half(2, 1), other(2, 1);
    for (int i = 0; i < 6; ++i) half.add(hi, hi, 0);
    for (int i = 0; i < 3; ++i) other.add(hi, lo, 1);
    other.add(hi, hi, -1);
    half.merge(other);
    half.solve(80);
    NEAR(half.g(hi), 1.0 / 3, 1e-12);
}

static View view(double mid, int32_t bid, int32_t ask, int inv) {
    return View{0, bid, ask, 5, 5, mid, {1, 0, 0, 0, 0}, inv};
}

static void test_quoter() {
    Quoter fixed;
    fixed.half = 0.5;
    Quotes q = fixed.quote(view(100.5, 100, 101, 0));
    CHECK(q.bid == 100 && q.ask == 101 && q.bid_on && q.ask_on);

    Quoter as;
    as.kind = Quoter::Inventory;
    as.gamma = 0.01;
    as.var = 0.3;
    as.k = 1.9;
    as.horizon = 300;
    // reservation price r = mid - q γ σ² τ, half-spread γσ²τ/2 + ln(1 + γ/k)/γ
    double risk = 0.01 * 0.3 * 300, h = 0.5 * risk + std::log1p(0.01 / 1.9) / 0.01;
    Quotes flat = as.quote(view(100.5, 90, 110, 0));
    CHECK(flat.bid == int32_t(std::floor(100.5 - h)) && flat.ask == int32_t(std::ceil(100.5 + h)));
    Quotes longq = as.quote(view(100.5, 90, 110, 4));
    CHECK(longq.bid == int32_t(std::floor(100.5 - 4 * risk - h)) && longq.ask == int32_t(std::ceil(100.5 - 4 * risk + h)));
    CHECK(longq.bid < flat.bid && longq.ask < flat.ask);  // long inventory leans both quotes down

    // the hard limit stops the side that would add to inventory
    Quotes full = as.quote(view(100.5, 100, 101, as.limit));
    CHECK(!full.bid_on && full.ask_on);

    // post only and never crossed, whatever the view
    Rng r(9);
    bool ok = true;
    for (int i = 0; i < 100000; ++i) {
        int32_t b = 1000 + r.below(10), a = b + 1 + r.below(4);
        double m = 0.5 * (a + b);
        Quoter qq = as;
        qq.kind = Quoter::Flow;
        qq.gamma = 0.0005 + 0.05 * r.uniform();
        qq.beta[2] = 2 * r.normal();
        View v = view(m, b, a, r.below(51) - 25);
        v.x[2] = 3 * r.normal();
        Quotes z = qq.quote(v);
        ok &= z.bid < z.ask && z.bid < a && z.ask > b;
    }
    CHECK(ok);
}

static void test_sim() {
    Params p;
    p.steps = 3000;
    p.warmup = 300;
    Book book(p.ticks, 1024);
    Quoter fixed, inv;
    inv.kind = Quoter::Inventory;
    inv.gamma = 0.005;
    inv.var = 0.3;
    inv.k = 1.9;

    DayStats a = run_day(p, fixed, 1, 3, book), b = run_day(p, fixed, 1, 3, book), c = run_day(p, inv, 1, 3, book);
    // same seed and day, same session
    CHECK(a.pnl == b.pnl && a.fills == b.fills && a.markout[2] == b.markout[2] && a.volume == b.volume);
    // a different quoter on the same day sees the same fair value path
    CHECK(a.fair_move == c.fair_move);
    CHECK(a.pnl != c.pnl);
    // closing markouts add up to cash plus inventory at the close
    NEAR(a.informed_pnl + a.noise_pnl, a.pnl, 1e-6);
    NEAR(c.informed_pnl + c.noise_pnl, c.pnl, 1e-6);
    CHECK(a.fills > 0 && a.informed_lots > 0 && a.noise_lots > 0);
    CHECK(a.inv_max <= fixed.limit + p.mm_size);

    // the regression's inputs come out one row per scored step
    Ols fit(kFeatures);
    MicroPrice mp(kMicroBuckets, kMicroSpreads);
    run_day(p, fixed, 1, 3, book, &fit, &mp);
    CHECK(fit.n() == size_t(p.steps - p.fair_horizon));
    double seen = 0;
    for (int x = 0; x < mp.states(); ++x) seen += mp.count(x);
    CHECK(seen > 0.9 * p.steps && seen < p.steps);

    // every lot a taker buys or sells comes off exactly one resting order
    CHECK(a.takers > 0 && a.rest_lots == a.volume && c.rest_lots == c.volume);
    // a micro-price of zero everywhere is the mid, so Micro quotes exactly as Inventory does
    Quoter flat = inv;
    flat.kind = Quoter::Micro;
    DayStats d = run_day(p, flat, 1, 3, book);
    CHECK(d.pnl == c.pnl && d.fills == c.fills && d.micro_sst > 0 && d.micro_sse == d.micro_sst);

    // the deep group fills in behind the touch, and leaves the fair value path alone
    Params deep = p;
    deep.bg_deep = 1;
    DayStats e = run_day(deep, fixed, 1, 3, book);
    CHECK(e.fair_move == a.fair_move && e.behind > a.behind + 1);

    // the thread count changes nothing
    std::vector<DayStats> one = run_days(p, inv, 5, 6, 1), three = run_days(p, inv, 5, 6, 3);
    bool same_days = true;
    for (size_t i = 0; i < one.size(); ++i) same_days &= one[i].pnl == three[i].pnl && one[i].volume == three[i].volume;
    CHECK(same_days);

    // a fitted market's parameters survive the round trip through a file
    Params q;
    q.sigma = 0.6921;
    q.bg_offset = 0.99531;
    q.inf_size = 7;
    q.bg_deep = 0.75;
    const char* path = "test.params.tmp";
    if (FILE* f = std::fopen(path, "w")) {
        write_params(f, q);
        std::fclose(f);
    }
    Params back;
    CHECK(read_params(path, back) && back.sigma == q.sigma && back.bg_offset == q.bg_offset && back.inf_size == 7 &&
          back.noise_rate == q.noise_rate && back.bg_deep == 0.75);
    std::remove(path);
}

int main() {
    test_rng();
    test_ladder();
    test_book_basics();
    test_book_against_reference();
    test_itch();
    test_feed();
    test_micro();
    test_ols_and_stats();
    test_quoter();
    test_sim();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
