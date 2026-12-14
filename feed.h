// replays one stock's itch messages into the Book. nasdaq names the resting order every
// execution hit, so the replay can check that price-time priority picks the same one
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "book.h"
#include "itch.h"

// a book operation, recorded so a benchmark can replay the day without parsing it again
struct Op {
    enum Kind : uint8_t { Add, Delete, Reduce, Execute, Replace } kind;
    Side side;  // Add, Replace: the order's; Execute: the taker's
    int32_t px, qty;
    OrderId id;  // Delete, Reduce, Replace: the order acted on
};

// what a message did, for whoever is watching the market
struct Event {
    enum Kind : uint8_t { None, Quote, Trade, Cross } kind = None;
    double px = 0;      // Trade, Cross: in ticks; hidden orders can trade between ticks
    int64_t shares = 0;
    int sgn = 0;        // Trade: +1 if the resting order was a buy, -1 a sell, 0 hidden
};

struct FeedChecks {
    uint64_t adds = 0, deletes = 0, cancels = 0, replaces = 0;
    uint64_t executions = 0;  // E: at the resting order's price
    uint64_t in_line = 0;     // ... that hit the order the book had first in line at the best price
    uint64_t with_price = 0;  // C: at another price, mostly in the crosses
    uint64_t hidden = 0, crosses = 0;
    uint64_t unknown = 0;     // a message for an order the book doesn't hold
    uint64_t crossing = 0;    // adds priced through the far side
    uint64_t off_ladder = 0, sub_penny = 0;
};

class Feed {
public:
    // ticks: the ladder's size; a price of p dollars sits at 100p
    explicit Feed(int32_t ticks) : book(ticks, 1 << 16) { ids_.reserve(1 << 18); }

    Book book;
    FeedChecks checks;
    std::vector<Op>* ops = nullptr;  // filled if set

    void clear() {
        book.clear();
        ids_.clear();
        far_.clear();
        checks = {};
    }

    Event apply(const itch::Msg& m) {
        Event e;
        switch (m.type) {
        case 'A':
        case 'F':
            ++checks.adds;
            add(m.ref, m.side == 'B' ? Side::Buy : Side::Sell, m.price, int64_t(m.shares), nullptr);
            e.kind = Event::Quote;
            break;
        case 'D': {
            ++checks.deletes;
            OrderId id = find(m.ref);
            if (id == kNoOrder) {
                far_.erase(m.ref);
                break;
            }
            record({Op::Delete, Side::Buy, 0, 0, id});
            book.cancel(id);
            ids_.erase(m.ref);
            e.kind = Event::Quote;
            break;
        }
        case 'X': {
            ++checks.cancels;
            OrderId id = find(m.ref);
            if (id == kNoOrder) break;
            record({Op::Reduce, Side::Buy, 0, int32_t(m.shares), id});
            book.reduce(id, int32_t(m.shares));
            if (!book.live(id)) ids_.erase(m.ref);
            e.kind = Event::Quote;
            break;
        }
        case 'E':
        case 'C': {
            OrderId id = find(m.ref);
            if (m.type == 'E') ++checks.executions;
            else ++checks.with_price;
            if (id == kNoOrder) break;
            Side rest = book.side_of(id);
            int32_t px = book.px_of(id), q = int32_t(m.shares);
            int32_t best = rest == Side::Buy ? book.best_bid() : book.best_ask();
            bool first = best == px && book.front(rest, px) == id && q <= book.qty_of(id);
            if (m.type == 'E' && first) {
                // a taker's order through the engine's own matching
                ++checks.in_line;
                Side taker = rest == Side::Buy ? Side::Sell : Side::Buy;
                record({Op::Execute, taker, px, q, id});
                book.ioc(taker, px, q, 0, fills_);
                fills_.clear();
            } else {
                record({Op::Reduce, Side::Buy, 0, q, id});
                book.reduce(id, q);
            }
            if (!book.live(id)) ids_.erase(m.ref);
            e.kind = m.type == 'C' && m.code == 'N' ? Event::Cross : Event::Trade;
            e.px = m.type == 'E' ? double(px) : m.price / 100.0;
            e.shares = q;
            e.sgn = rest == Side::Buy ? 1 : -1;
            break;
        }
        case 'U': {
            ++checks.replaces;
            Side s = Side::Buy;
            OrderId id = find(m.ref, &s);
            if (id == kNoOrder && !far_.count(m.ref)) break;
            far_.erase(m.ref);
            if (id != kNoOrder) {
                book.cancel(id);
                ids_.erase(m.ref);
            }
            // a replace loses its place in line
            add(m.new_ref, s, m.price, int64_t(m.shares), id == kNoOrder ? nullptr : &id);
            e.kind = Event::Quote;
            break;
        }
        case 'P':
            ++checks.hidden;
            e.kind = Event::Trade;
            e.px = m.price / 100.0;
            e.shares = int64_t(m.shares);
            break;
        case 'Q':
            ++checks.crosses;
            e.kind = Event::Cross;
            e.px = m.price / 100.0;
            e.shares = int64_t(m.shares);
            break;
        default: break;
        }
        return e;
    }

private:
    // the engine's id for a nasdaq order, or kNoOrder; an order priced off the ladder is
    // known but not in the book
    OrderId find(uint64_t ref, Side* side = nullptr) {
        if (auto it = ids_.find(ref); it != ids_.end()) {
            if (side) *side = book.side_of(it->second);
            return it->second;
        }
        if (auto it = far_.find(ref); it != far_.end()) {
            if (side) *side = it->second;
            return kNoOrder;
        }
        ++checks.unknown;
        return kNoOrder;
    }

    // replaced: the order a Replace cancelled, recorded with the add as one op
    void add(uint64_t ref, Side s, uint32_t price, int64_t shares, const OrderId* replaced) {
        if (price % 100) ++checks.sub_penny;
        int64_t px = price / 100;
        if (px >= book.ticks() || shares <= 0 || shares > INT32_MAX) {
            ++checks.off_ladder;
            far_[ref] = s;
            if (replaced) record({Op::Delete, Side::Buy, 0, 0, *replaced});
            return;
        }
        if (s == Side::Buy ? px >= book.best_ask() : px <= book.best_bid()) ++checks.crossing;
        if (replaced) record({Op::Replace, s, int32_t(px), int32_t(shares), *replaced});
        else record({Op::Add, s, int32_t(px), int32_t(shares), kNoOrder});
        OrderId id = book.limit(s, int32_t(px), int32_t(shares), 0, fills_);
        fills_.clear();
        if (id != kNoOrder) ids_[ref] = id;
    }

    void record(const Op& op) {
        if (ops) ops->push_back(op);
    }

    std::unordered_map<uint64_t, OrderId> ids_;
    std::unordered_map<uint64_t, Side> far_;
    std::vector<Fill> fills_;
};
