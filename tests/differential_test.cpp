// Drives OrderBook and the reference book in RefBook.h with the same random messages, and
// checks after every message that they agree: on the result, the id, the fills in order, and
// every level's quantity and queue. Each seed picks a small book, so it fills up, orders
// cross and queue, fills empty makers, and freed slots are reused under stale ids
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "RefBook.h"
#include "lob/OrderBook.h"

namespace {
using namespace lob;
using ref::RefBook;

constexpr std::uint64_t SEEDS = 200;
constexpr std::size_t MESSAGES_PER_SEED = 10'000;
// Every this many messages, and after the last one, the check also reads every price in and
// just outside the band, and the ids that left the book lately
constexpr std::size_t FULL_CHECK_EVERY = 64;
constexpr std::size_t RECENT_IDS = 64;
constexpr std::size_t HISTORY = 12;

// std::uniform_int_distribution differs between standard libraries, so this reduces the raw
// numbers itself, and a seed gives the same messages under Clang and GCC
class Rng {
   public:
    explicit Rng(const std::uint64_t seed) : engine_(seed) {}

    std::uint64_t raw() { return engine_(); }
    // In [0, n)
    std::uint64_t below(const std::uint64_t n) { return engine_() % n; }
    // In [lo, hi]
    std::int64_t between(const std::int64_t lo, const std::int64_t hi) {
        return lo + static_cast<std::int64_t>(below(static_cast<std::uint64_t>(hi - lo) + 1));
    }
    bool chance(const std::uint64_t percent) { return below(100) < percent; }
    template <typename T, std::size_t N>
    T pick(const std::array<T, N>& from) {
        return from[below(N)];
    }

   private:
    std::mt19937_64 engine_;
};

// The shape of one seed's book and messages
struct Config {
    std::uint32_t max_orders;
    PriceBand band;
    Price spread;  // most prices fall within this of the middle of the band
    Qty max_qty;
};

Config pick_config(Rng& rng) {
    const auto max_orders = rng.pick(std::array<std::uint32_t, 6>{1, 2, 3, 8, 32, 128});
    const Price width = rng.pick(std::array<Price, 5>{1, 2, 7, 32, 300});
    // Some bands start below zero, so negative prices get tested too
    const Price lo = rng.between(-50, 50);
    return {.max_orders = max_orders,
            .band = {.lo = lo, .hi = lo + width},
            .spread = rng.pick(std::array<Price, 5>{0, 1, 3, 10, 100}),
            .max_qty = rng.pick(std::array<Qty, 3>{1, 3, 10})};
}

enum class Kind : std::uint8_t { Submit, Add, Cancel, Modify, EndSession, MoveBand };

struct Message {
    Kind kind;
    Order order{};          // Submit, Add
    OrderId id = NO_ORDER;  // Cancel, Modify
    Price price = 0;        // Modify, and the new lo for MoveBand
    Qty qty = 0;            // Modify
};

// Makes each message from the reference book as it stands, so cancels and modifies mostly
// name resting orders, and prices follow the band when it moves
class Generator {
   public:
    Generator(Rng& rng, const Config& config) : rng_(rng), config_(config) {}

    Message next(const RefBook& ref) {
        const PriceBand band = ref.band();
        const std::uint64_t roll = rng_.below(100);
        if (roll < 45) {
            return {.kind = Kind::Submit, .order = order(band)};
        }
        if (roll < 48) {
            return {.kind = Kind::Submit, .order = bad_qty(band)};
        }
        if (roll < 53) {
            // add() is how the feed rests orders, so it gets the orders a feed has
            Order resting = order(band);
            resting.type = OrderType::Limit;
            resting.tif = rng_.chance(50) ? Tif::Gtc : Tif::Day;
            return {.kind = Kind::Add, .order = resting};
        }
        if (roll < 73) {
            return {.kind = Kind::Cancel, .id = target(ref)};
        }
        if (roll < 95) {
            return modify(ref);
        }
        if (roll < 98) {
            return {.kind = Kind::MoveBand, .price = band.lo + band_shift(band)};
        }
        return {.kind = Kind::EndSession};
    }

    // An id the book handed out, for later messages to name once it's gone
    void handed_out(const OrderId id) {
        if (recent_.size() < RECENT_IDS) {
            recent_.push_back(id);
        } else {
            recent_[next_recent_++ % RECENT_IDS] = id;
        }
    }
    const std::vector<OrderId>& recent() const { return recent_; }

   private:
    Price price(const PriceBand band) {
        switch (rng_.below(20)) {
            case 0:
                return band.lo - rng_.between(1, 3);
            case 1:
                return band.hi + rng_.between(0, 2);
            case 2:
                return band.lo;
            case 3:
                return band.hi - 1;
            default: {
                const Price mid = band.lo + (band.hi - band.lo) / 2;
                return std::clamp(mid + rng_.between(-config_.spread, config_.spread), band.lo,
                                  band.hi - 1);
            }
        }
    }

    Qty qty() { return rng_.between(1, config_.max_qty); }

    Tif tif() {
        const std::uint64_t roll = rng_.below(10);
        if (roll < 4) {
            return Tif::Gtc;
        }
        if (roll < 6) {
            return Tif::Day;
        }
        return roll < 8 ? Tif::Ioc : Tif::Fok;
    }

    Order order(const PriceBand band) {
        Order order{.price = price(band),
                    .original = qty(),
                    .side = rng_.chance(50) ? Side::Buy : Side::Sell,
                    .tif = tif(),
                    .type = rng_.chance(10) ? OrderType::Market : OrderType::Limit};
        if (rng_.chance(25)) {
            order.remaining = rng_.between(1, order.original);
        }
        return order;
    }

    Order bad_qty(const PriceBand band) {
        Order bad = order(band);
        switch (rng_.below(3)) {
            case 0:
                bad.original = bad.remaining = 0;
                break;
            case 1:
                bad.original = bad.remaining = -rng_.between(1, 5);
                break;
            default:
                bad.remaining = bad.original + rng_.between(1, 3);
                break;
        }
        return bad;
    }

    // Mostly a resting order, sometimes an id that may have left the book, and sometimes one
    // the book never handed out
    OrderId target(const RefBook& ref) {
        const std::uint64_t roll = rng_.below(100);
        if (roll < 85 && ref.size() > 0) {
            return ref.orders()[rng_.below(ref.size())].id;
        }
        if (roll < 97 && !recent_.empty()) {
            return recent_[rng_.below(recent_.size())];
        }
        switch (rng_.below(3)) {
            case 0:
                return NO_ORDER;
            case 1:
                return 0;
            default:
                return rng_.raw();
        }
    }

    Message modify(const RefBook& ref) {
        Message msg{.kind = Kind::Modify, .id = target(ref)};
        const auto& orders = ref.orders();
        const auto order = std::ranges::find_if(
            orders, [&](const RefBook::Resting& resting) { return resting.id == msg.id; });
        if (order == orders.end()) {
            msg.price = price(ref.band());
            msg.qty = qty();
            return msg;
        }

        const std::uint64_t qty_roll = rng_.below(100);
        if (qty_roll < 8) {
            msg.qty = -rng_.between(0, 2);
        } else if (qty_roll < 40) {
            msg.qty = rng_.between(1, order->remaining);
        } else if (qty_roll < 55) {
            msg.qty = order->remaining;
        } else {
            msg.qty = rng_.between(1, 2 * config_.max_qty);
        }

        const std::uint64_t price_roll = rng_.below(100);
        if (price_roll < 45) {
            msg.price = order->price;
        } else if (price_roll < 90) {
            const Price step = rng_.between(1, config_.spread + 2);
            msg.price = order->price + (rng_.chance(50) ? step : -step);
        } else {
            msg.price = price(ref.band());
        }
        return msg;
    }

    // Mostly a short move, which fails if it would leave a resting order outside. Sometimes a
    // long one, which only an empty book takes
    Price band_shift(const PriceBand band) {
        const Price width = band.hi - band.lo;
        if (rng_.chance(10)) {
            return rng_.between(-10 * width - 100, 10 * width + 100);
        }
        return rng_.between(-width, width);
    }

    Rng& rng_;
    Config config_;
    std::vector<OrderId> recent_;
    std::size_t next_recent_ = 0;
};

// Ids print as slot and generation, so a stale id's slot is easy to spot
std::string show(const OrderId id) {
    if (id == NO_ORDER) {
        return "none";
    }
    return std::to_string(id & 0xffff'ffff) + "g" + std::to_string(id >> 32);
}

std::string show(const Result result) {
    switch (result) {
        case Result::Ok:
            return "Ok";
        case Result::UnknownId:
            return "UnknownId";
        case Result::BadQty:
            return "BadQty";
        case Result::BookFull:
            return "BookFull";
        case Result::OutOfBand:
            return "OutOfBand";
    }
    return "?";
}

std::string show(const std::optional<Price> price) {
    return price ? std::to_string(*price) : "none";
}

std::string show(const std::vector<Fill>& fills) {
    std::string out = "[";
    for (const Fill& fill : fills) {
        out += (out.size() > 1 ? ", " : "") + show(fill.maker) + " fills " + show(fill.taker) +
               " " + std::to_string(fill.qty) + " @ " + std::to_string(fill.price);
    }
    return out + "]";
}

std::string show(const std::vector<OrderId>& ids) {
    std::string out = "[";
    for (const OrderId id : ids) {
        out += (out.size() > 1 ? " " : "") + show(id);
    }
    return out + "]";
}

const char* show(const Side side) { return side == Side::Buy ? "buy" : "sell"; }

const char* show(const Tif tif) {
    switch (tif) {
        case Tif::Gtc:
            return "gtc";
        case Tif::Ioc:
            return "ioc";
        case Tif::Fok:
            return "fok";
        case Tif::Day:
            return "day";
    }
    return "?";
}

std::string show(const Config& config) {
    return "max_orders " + std::to_string(config.max_orders) + ", band [" +
           std::to_string(config.band.lo) + ", " + std::to_string(config.band.hi) + "), spread " +
           std::to_string(config.spread) + ", max_qty " + std::to_string(config.max_qty);
}

std::string show(const Message& msg) {
    std::ostringstream out;
    switch (msg.kind) {
        case Kind::Submit:
        case Kind::Add:
            out << (msg.kind == Kind::Submit ? "submit " : "add ") << show(msg.order.side) << " ";
            if (msg.order.type == OrderType::Market) {
                out << "market";
            } else {
                out << msg.order.price;
            }
            out << " x " << msg.order.original;
            if (msg.order.remaining != msg.order.original) {
                out << " (remaining " << msg.order.remaining << ")";
            }
            out << " " << show(msg.order.tif);
            break;
        case Kind::Cancel:
            out << "cancel " << show(msg.id);
            break;
        case Kind::Modify:
            out << "modify " << show(msg.id) << " to " << msg.price << " x " << msg.qty;
            break;
        case Kind::EndSession:
            out << "end_session";
            break;
        case Kind::MoveBand:
            out << "move_band to lo " << msg.price;
            break;
    }
    return out.str();
}

struct LevelView {
    Qty qty = 0;
    std::vector<OrderId> ids;  // front of the queue first
};
using Levels = std::array<std::map<Price, LevelView>, 2>;  // indexed by side

Levels levels_of(const RefBook& ref) {
    Levels levels;
    for (const RefBook::Resting& order : ref.orders()) {
        LevelView& level = levels[static_cast<std::size_t>(order.side)][order.price];
        level.qty += order.remaining;
        level.ids.push_back(order.id);
    }
    return levels;
}

// What the two books did with one message
struct Outcome {
    Result book;
    Result ref;
    OrderId id = NO_ORDER;      // what the book's submit or add returned
    bool ref_gives_id = false;  // whether the reference says the order got an id
};

Outcome apply(OrderBook& book, RefBook& ref, const Message& msg, std::vector<Fill>& got,
              std::vector<Fill>& want) {
    auto on_fill = [&](const Fill& fill) { got.push_back(fill); };
    switch (msg.kind) {
        case Kind::Submit: {
            const Placed placed = book.submit(msg.order, on_fill);
            const Result result = ref.submit(msg.order, placed.id, want);
            // Only an order turned away before matching goes without an id
            return {placed.result, result, placed.id,
                    result != Result::BadQty && result != Result::OutOfBand};
        }
        case Kind::Add: {
            const Placed placed = book.add(msg.order);
            const Result result = ref.add(msg.order, placed.id);
            return {placed.result, result, placed.id, result == Result::Ok};
        }
        case Kind::Cancel:
            return {book.cancel(msg.id), ref.cancel(msg.id)};
        case Kind::Modify:
            return {book.modify(msg.id, msg.price, msg.qty, on_fill),
                    ref.modify(msg.id, msg.price, msg.qty, want)};
        case Kind::EndSession:
            book.end_session();
            ref.end_session();
            return {Result::Ok, Result::Ok};
        case Kind::MoveBand:
            return {book.move_band(msg.price), ref.move_band(msg.price)};
    }
    return {Result::Ok, Result::Ok};
}

// What differs between the books' state, or an empty string. A full check also reads every
// price in and next to the band, and the recent ids the reference says have left
std::string state_difference(const OrderBook& book, const RefBook& ref, const bool full,
                             const std::vector<OrderId>& recent) {
    if (book.size() != ref.size()) {
        return "size: book " + std::to_string(book.size()) + ", ref " + std::to_string(ref.size());
    }
    if (book.best_bid() != ref.best_bid()) {
        return "best bid: book " + show(book.best_bid()) + ", ref " + show(ref.best_bid());
    }
    if (book.best_ask() != ref.best_ask()) {
        return "best ask: book " + show(book.best_ask()) + ", ref " + show(ref.best_ask());
    }
    const std::optional<Price> spread = ref.best_bid() && ref.best_ask()
                                            ? std::optional(*ref.best_ask() - *ref.best_bid())
                                            : std::nullopt;
    if (book.spread() != spread) {
        return "spread: book " + show(book.spread()) + ", ref " + show(spread);
    }
    for (const RefBook::Resting& order : ref.orders()) {
        if (!book.contains(order.id)) {
            return "book doesn't contain resting order " + show(order.id);
        }
    }

    const Levels levels = levels_of(ref);
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (const auto& [price, level] : levels[static_cast<std::size_t>(side)]) {
            if (book.level_qty(side, price) != level.qty) {
                return std::string(show(side)) + " qty at " + std::to_string(price) + ": book " +
                       std::to_string(book.level_qty(side, price)) + ", ref " +
                       std::to_string(level.qty);
            }
            if (book.orders_at(side, price) != level.ids) {
                return std::string(show(side)) + " queue at " + std::to_string(price) + ": book " +
                       show(book.orders_at(side, price)) + ", ref " + show(level.ids);
            }
        }
    }
    if (!full) {
        return {};
    }

    const PriceBand band = ref.band();
    for (const Side side : {Side::Buy, Side::Sell}) {
        const auto& side_levels = levels[static_cast<std::size_t>(side)];
        for (Price price = band.lo - 2; price <= band.hi + 1; ++price) {
            if (side_levels.contains(price)) {
                continue;
            }
            if (book.level_qty(side, price) != 0 || !book.orders_at(side, price).empty()) {
                return std::string(show(side)) + " level at " + std::to_string(price) +
                       " in the book but not the ref: qty " +
                       std::to_string(book.level_qty(side, price)) + ", queue " +
                       show(book.orders_at(side, price));
            }
        }
    }
    for (const OrderId id : recent) {
        if (!ref.contains(id) && book.contains(id)) {
            return "book still contains " + show(id) + ", which has left";
        }
    }
    return {};
}

std::string dump(const Levels& levels) {
    std::ostringstream out;
    for (const Side side : {Side::Buy, Side::Sell}) {
        out << "    " << (side == Side::Buy ? "bids:" : "asks:");
        const auto& side_levels = levels[static_cast<std::size_t>(side)];
        auto print = [&](const auto& entry) {
            out << " " << entry.first << " (" << entry.second.qty << ") " << show(entry.second.ids);
        };
        if (side == Side::Buy) {
            std::for_each(side_levels.rbegin(), side_levels.rend(), print);
        } else {
            std::for_each(side_levels.begin(), side_levels.end(), print);
        }
        out << "\n";
    }
    return out.str();
}

// The book's levels, read through its queries over the band
Levels levels_of(const OrderBook& book, const PriceBand band) {
    Levels levels;
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (Price price = band.lo; price < band.hi; ++price) {
            if (std::vector<OrderId> ids = book.orders_at(side, price); !ids.empty()) {
                levels[static_cast<std::size_t>(side)][price] = {book.level_qty(side, price),
                                                                 std::move(ids)};
            }
        }
    }
    return levels;
}

// Counts of the paths the messages took, over every seed. If one stays at zero the generator
// never reached that path, and agreeing there proves nothing
struct Coverage {
    std::size_t fills = 0;
    std::size_t bad_qty = 0;
    std::size_t submit_out_of_band = 0;
    std::size_t submit_book_full = 0;
    std::size_t add_book_full = 0;
    std::size_t fok_killed = 0;
    std::size_t market_traded = 0;
    std::size_t unknown_id = 0;
    std::size_t modify_in_place = 0;
    std::size_t modify_traded = 0;
    std::size_t modify_out_of_band = 0;
    std::size_t band_moved = 0;
    std::size_t band_refused = 0;
    std::size_t day_orders_ended = 0;
};

void count(Coverage& coverage, const Message& msg, const Outcome& outcome,
           const std::vector<Fill>& fills, const std::size_t size_before,
           const std::size_t size_after, const bool in_place, const bool band_changed) {
    coverage.fills += fills.size();
    switch (msg.kind) {
        case Kind::Submit:
            coverage.bad_qty += outcome.ref == Result::BadQty;
            coverage.submit_out_of_band += outcome.ref == Result::OutOfBand;
            coverage.submit_book_full += outcome.ref == Result::BookFull;
            coverage.fok_killed += msg.order.tif == Tif::Fok && outcome.ref == Result::Ok &&
                                   fills.empty() && msg.order.type == OrderType::Limit;
            coverage.market_traded += msg.order.type == OrderType::Market && !fills.empty();
            return;
        case Kind::Add:
            coverage.add_book_full += outcome.ref == Result::BookFull;
            return;
        case Kind::Cancel:
            coverage.unknown_id += outcome.ref == Result::UnknownId;
            return;
        case Kind::Modify:
            coverage.unknown_id += outcome.ref == Result::UnknownId;
            coverage.modify_in_place += in_place;
            coverage.modify_traded += !fills.empty();
            coverage.modify_out_of_band += outcome.ref == Result::OutOfBand;
            return;
        case Kind::EndSession:
            coverage.day_orders_ended += size_after < size_before;
            return;
        case Kind::MoveBand:
            coverage.band_moved += outcome.ref == Result::Ok && band_changed && size_after > 0;
            coverage.band_refused += outcome.ref == Result::OutOfBand;
            return;
    }
}

// Whether the reference will change the order where it stands
bool modifies_in_place(const RefBook& ref, const Message& msg) {
    if (msg.kind != Kind::Modify || msg.qty <= 0 || !ref.band().contains(msg.price)) {
        return false;
    }
    const auto& orders = ref.orders();
    const auto order = std::ranges::find_if(
        orders, [&](const RefBook::Resting& resting) { return resting.id == msg.id; });
    return order != orders.end() && order->price == msg.price && msg.qty <= order->remaining;
}

struct Step {
    std::size_t index;
    Message msg;
    Outcome outcome;
    std::size_t fills;
};

// Runs one seed, and returns a report of the first difference, or an empty string
std::string run_seed(const std::uint64_t seed, Coverage& coverage) {
    Rng rng(seed);
    const Config config = pick_config(rng);
    OrderBook book(config.max_orders, config.band);
    RefBook ref(config.max_orders, config.band);
    Generator generator(rng, config);
    std::unordered_set<OrderId> handed_out;
    std::deque<Step> history;
    std::vector<Fill> got;
    std::vector<Fill> want;

    for (std::size_t i = 0; i < MESSAGES_PER_SEED; ++i) {
        const Message msg = generator.next(ref);
        const std::size_t size_before = ref.size();
        const PriceBand band_before = ref.band();
        const bool in_place = modifies_in_place(ref, msg);
        got.clear();
        want.clear();
        const Outcome outcome = apply(book, ref, msg, got, want);

        std::string difference;
        if (outcome.book != outcome.ref) {
            difference = "result: book " + show(outcome.book) + ", ref " + show(outcome.ref);
        } else if ((outcome.id != NO_ORDER) != outcome.ref_gives_id) {
            difference = "id: book gave " + show(outcome.id) + ", but the ref says the order " +
                         (outcome.ref_gives_id ? "gets one" : "doesn't get one");
        } else if (outcome.id != NO_ORDER && !handed_out.insert(outcome.id).second) {
            difference = "id " + show(outcome.id) + " was handed out before";
        } else if (got != want) {
            difference = "fills: book " + show(got) + ", ref " + show(want);
        } else {
            const bool full = (i + 1) % FULL_CHECK_EVERY == 0 || i + 1 == MESSAGES_PER_SEED;
            difference = state_difference(book, ref, full, generator.recent());
        }

        if (!difference.empty()) {
            std::ostringstream report;
            report << "seed " << seed << " (" << show(config) << ")\n"
                   << "message " << i << ": " << show(msg) << "\n"
                   << "  " << difference << "\n"
                   << "messages before it:\n";
            for (const Step& step : history) {
                report << "  " << step.index << ": " << show(step.msg) << " -> "
                       << show(step.outcome.book);
                if (step.outcome.id != NO_ORDER) {
                    report << " " << show(step.outcome.id);
                }
                report << ", " << step.fills << " fills\n";
            }
            report << "the ref after it:\n"
                   << dump(levels_of(ref)) << "the book after it, read over the ref's band:\n"
                   << dump(levels_of(book, ref.band()));
            return report.str();
        }

        if (outcome.id != NO_ORDER) {
            generator.handed_out(outcome.id);
        }
        count(coverage, msg, outcome, want, size_before, ref.size(), in_place,
              ref.band().lo != band_before.lo);
        history.push_back({i, msg, outcome, want.size()});
        if (history.size() > HISTORY) {
            history.pop_front();
        }
    }
    return {};
}

TEST(Differential, OrderBookAgreesWithReferenceBook) {
    Coverage coverage;
    for (std::uint64_t seed = 1; seed <= SEEDS; ++seed) {
        const std::string failure = run_seed(seed, coverage);
        ASSERT_TRUE(failure.empty()) << failure;
    }

    const std::pair<const char*, std::size_t> paths[] = {
        {"fills", coverage.fills},
        {"submits with a bad quantity", coverage.bad_qty},
        {"submits outside the band", coverage.submit_out_of_band},
        {"submits to a full book", coverage.submit_book_full},
        {"adds to a full book", coverage.add_book_full},
        {"FOK limit orders killed", coverage.fok_killed},
        {"market orders that traded", coverage.market_traded},
        {"cancels and modifies of unknown ids", coverage.unknown_id},
        {"modifies in place", coverage.modify_in_place},
        {"modifies that traded", coverage.modify_traded},
        {"modifies outside the band", coverage.modify_out_of_band},
        {"band moves with orders resting", coverage.band_moved},
        {"band moves refused", coverage.band_refused},
        {"end_sessions that removed orders", coverage.day_orders_ended},
    };
    for (const auto& [path, times] : paths) {
        EXPECT_GT(times, 0u) << "no message reached this path: " << path;
    }
}

}  // namespace
