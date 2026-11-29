#pragma once
#include <lob/CoreTypes.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

namespace lob::ref {

// A second order book, for the differential test to check OrderBook against. It follows the
// rules in the README and the behaviour tests, not OrderBook.cpp, and it's meant to be
// obviously right rather than fast: every query and every match is a scan of one vector.
class RefBook {
   public:
    struct Resting {
        OrderId id;
        Side side;
        Price price;
        Qty remaining;
        Tif tif;
    };

    RefBook(const std::size_t max_orders, const PriceBand band)
        : max_orders_(max_orders), band_(band) {}

    // Rests the order without matching it
    Result add(const Order& order, const OrderId id) {
        if (!valid_qty(order)) {
            return Result::BadQty;
        }
        if (!band_.contains(order.price)) {
            return Result::OutOfBand;
        }
        if (full()) {
            return Result::BookFull;
        }
        orders_.push_back({id, order.side, order.price, order.remaining, order.tif});
        return Result::Ok;
    }

    Result submit(const Order& order, const OrderId id, std::vector<Fill>& fills) {
        if (!valid_qty(order)) {
            return Result::BadQty;
        }
        if (order.type == OrderType::Limit && !band_.contains(order.price)) {
            return Result::OutOfBand;
        }
        Qty left = order.remaining;
        if (order.tif == Tif::Fok && available(order) < left) {
            return Result::Ok;
        }
        trade(order.side, order.type, order.price, id, left, fills);

        const bool rests = left > 0 && order.type == OrderType::Limit &&
                           (order.tif == Tif::Gtc || order.tif == Tif::Day);
        if (!rests) {
            return Result::Ok;
        }
        if (full()) {
            return Result::BookFull;
        }
        orders_.push_back({id, order.side, order.price, left, order.tif});
        return Result::Ok;
    }

    Result cancel(const OrderId id) {
        const auto it = find(id);
        if (it == orders_.end()) {
            return Result::UnknownId;
        }
        orders_.erase(it);
        return Result::Ok;
    }

    Result modify(const OrderId id, const Price price, const Qty qty, std::vector<Fill>& fills) {
        const auto it = find(id);
        if (it == orders_.end()) {
            return Result::UnknownId;
        }
        if (qty <= 0) {
            orders_.erase(it);
            return Result::Ok;
        }
        if (!band_.contains(price)) {
            return Result::OutOfBand;
        }
        if (price == it->price && qty <= it->remaining) {
            it->remaining = qty;
            return Result::Ok;
        }

        Resting moved = *it;
        orders_.erase(it);
        moved.price = price;
        moved.remaining = qty;
        trade(moved.side, OrderType::Limit, price, id, moved.remaining, fills);
        if (moved.remaining > 0) {
            orders_.push_back(moved);
        }
        return Result::Ok;
    }

    void end_session() {
        std::erase_if(orders_, [](const Resting& order) { return order.tif == Tif::Day; });
    }

    // The band keeps its width. It moves only if every resting order is inside the new one
    Result move_band(const Price lo) {
        const PriceBand moved{.lo = lo, .hi = lo + (band_.hi - band_.lo)};
        const bool all_inside = std::ranges::all_of(
            orders_, [&](const Resting& order) { return moved.contains(order.price); });
        if (!all_inside) {
            return Result::OutOfBand;
        }
        band_ = moved;
        return Result::Ok;
    }

    std::optional<Price> best_bid() const { return best(Side::Buy); }
    std::optional<Price> best_ask() const { return best(Side::Sell); }
    std::size_t size() const { return orders_.size(); }
    bool contains(const OrderId id) const {
        return std::ranges::any_of(orders_, [&](const Resting& order) { return order.id == id; });
    }
    PriceBand band() const { return band_; }
    // In the order they joined their queues
    const std::vector<Resting>& orders() const { return orders_; }

   private:
    using Iterator = std::vector<Resting>::iterator;

    static bool valid_qty(const Order& order) {
        return order.remaining > 0 && order.remaining <= order.original;
    }
    static Side opposite(const Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }
    static bool better(const Side side, const Price a, const Price b) {
        return side == Side::Buy ? a > b : a < b;
    }
    // Whether a taker trades with a maker resting at maker_price
    static bool trades_at(const Side taker_side, const OrderType type, const Price limit,
                          const Price maker_price) {
        if (type == OrderType::Market) {
            return true;
        }
        return taker_side == Side::Buy ? maker_price <= limit : maker_price >= limit;
    }

    bool full() const { return orders_.size() == max_orders_; }

    Iterator find(const OrderId id) {
        return std::ranges::find_if(orders_, [&](const Resting& order) { return order.id == id; });
    }

    std::optional<Price> best(const Side side) const {
        std::optional<Price> best;
        for (const Resting& order : orders_) {
            if (order.side == side && (!best || better(side, order.price, *best))) {
                best = order.price;
            }
        }
        return best;
    }

    Qty available(const Order& order) const {
        Qty total = 0;
        for (const Resting& maker : orders_) {
            if (maker.side == opposite(order.side) &&
                trades_at(order.side, order.type, order.price, maker.price)) {
                total += maker.remaining;
            }
        }
        return total;
    }

    Iterator front(const Side side) {
        const std::optional<Price> price = best(side);
        if (!price) {
            return orders_.end();
        }
        return std::ranges::find_if(orders_, [&](const Resting& order) {
            return order.side == side && order.price == *price;
        });
    }

    void trade(const Side side, const OrderType type, const Price limit, const OrderId taker,
               Qty& left, std::vector<Fill>& fills) {
        while (left > 0) {
            const auto maker = front(opposite(side));
            if (maker == orders_.end() || !trades_at(side, type, limit, maker->price)) {
                return;
            }
            const Qty qty = std::min(left, maker->remaining);
            fills.push_back(
                {.maker = maker->id, .taker = taker, .price = maker->price, .qty = qty});
            left -= qty;
            maker->remaining -= qty;
            if (maker->remaining == 0) {
                orders_.erase(maker);
            }
        }
    }

    std::size_t max_orders_;
    PriceBand band_;
    std::vector<Resting> orders_;
};

}  // namespace lob::ref
