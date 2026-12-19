#pragma once

#include "order_book.hpp"
#include <vector>

// Match incoming order against the book, writing fills into `trades`.
void match_into(Order &incoming, OrderBook &book, std::vector<Trade> &trades);

// Convenience wrapper that allocates and returns the trade vector.
[[nodiscard]] std::vector<Trade> match(Order &incoming, OrderBook &book);

enum class Status {
    Accepted,
    Invalid,
    Duplicate,
    Unknown,
    WouldCross,
    Unfilled,
    SelfTrade,
    Exhausted
};
enum class Kind { Ack, Reject, Trade, Cancel, Expire };
struct Event {
    uint64_t sequence;
    Kind kind;
    Status status;
    uint64_t id;
    int64_t quantity;
    Trade trade{};
};
class MatchingEngine {
    uint64_t sequence = 0;
    STP policy;
    std::vector<Trade> fills;
    std::vector<Event> events;
    const std::vector<Event> &process(Order order, bool replace, uint64_t old, bool modify);

  public:
    OrderBook book;
    explicit MatchingEngine(STP stp = STP::Allow,
                            std::pmr::memory_resource *mr = std::pmr::new_delete_resource(),
                            size_t reserve = 64)
        : policy(stp), book(mr) {
        fills.reserve(reserve);
        events.reserve(fills.capacity() + 3);
    }
    const std::vector<Event> &submit(Order order) { return process(order, false, 0, false); }
    const std::vector<Event> &cancel(uint64_t id) {
        return submit({id, 0, 0, Side::BUY, OrderType::CANCEL});
    }
    const std::vector<Event> &modify(uint64_t id, int64_t price, int64_t qty);
    const std::vector<Event> &replace(uint64_t id, Order order) {
        return process(order, true, id, false);
    }
};
