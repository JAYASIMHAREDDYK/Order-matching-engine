#include "matching_engine.hpp"
#include <algorithm>
#include <stdexcept>
namespace {
void unlink(OrderBook &b, OrderLocation loc) {
    auto &levels = loc.iter->side == Side::BUY ? b.bids : b.asks;
    auto &q = loc.level->second;
    q.erase(loc.iter);
    if (q.empty())
        levels.erase(loc.level);
}
// Stage the new node while the original order is still live.
void rest(OrderBook &b, const Order &o, int64_t remaining) {
    auto &levels = o.side == Side::BUY ? b.bids : b.asks;
    auto level = levels.try_emplace(o.price).first;
    auto &q = level->second;
    try {
        q.push_back(o);
        q.back().quantity = remaining;
        try {
            b.order_index.insert_or_assign(o.order_id, OrderLocation{level, std::prev(q.end())});
        } catch (...) {
            q.pop_back();
            throw;
        }
    } catch (...) {
        if (q.empty())
            levels.erase(level);
        throw;
    }
}
Status execute(Order &o, OrderBook &b, std::vector<Trade> &fills, STP policy,
               bool replacing = false, uint64_t old = 0, bool modify = false,
               std::vector<Event> *events = nullptr) {
    fills.clear();
    auto &idx = b.order_index;
    if (o.type == OrderType::CANCEL) {
        if (replacing)
            return Status::Invalid;
        auto it = idx.find(o.order_id);
        if (it == idx.end())
            return Status::Unknown;
        auto loc = it->second;
        idx.erase(it);
        unlink(b, loc);
        return Status::Accepted;
    }
    if (replacing && !idx.count(old))
        return Status::Unknown;
    if (o.quantity <= 0 || o.side > Side::SELL || o.type > OrderType::MARKET || o.tif > TIF::FOK ||
        (o.type == OrderType::LIMIT && (o.price <= 0 || o.price == INT64_MAX)) ||
        (o.post_only && (o.type != OrderType::LIMIT || o.tif != TIF::GTC)))
        return Status::Invalid;
    if ((!replacing || old != o.order_id) && idx.count(o.order_id))
        return Status::Duplicate;
    OrderLocation previous{};
    if (replacing) {
        previous = idx.at(old);
        auto &orig = *previous.iter;
        if (orig.side != o.side || orig.owner != o.owner)
            return Status::Invalid;
        if (modify && orig.price == o.price && orig.quantity >= o.quantity) {
            orig.quantity = o.quantity;
            return Status::Accepted;
        }
    }
    // Plan against immutable queues. Subtract from demand to avoid aggregate overflow.
    auto &opposite = o.side == Side::BUY ? b.asks : b.bids;
    auto left = o.quantity;
    for (const auto &[price, q] : opposite) {
        if (o.type == OrderType::LIMIT && (o.side == Side::BUY ? price > o.price : price < o.price))
            break;
        if (o.post_only)
            return Status::WouldCross;
        // One maker covers demand. No residual placement or further checks.
        auto &first = q.front();
        if (!replacing && fills.empty() && first.quantity >= left) {
            if (policy == STP::RejectIncoming && o.owner && first.owner == o.owner)
                return Status::SelfTrade;
            fills.push_back({o.order_id, first.order_id, price, left});
            // Engine constructors reserve at least three events (ack + one fill).
            auto &queue = opposite.begin()->second;
            queue.front().quantity -= left;
            if (!queue.front().quantity) {
                idx.erase(fills.front().passive_id);
                queue.pop_front();
                if (queue.empty())
                    opposite.erase(opposite.begin());
            }
            o.quantity = 0;
            return Status::Accepted;
        }
        for (const auto &passive : q) {
            if (policy == STP::RejectIncoming && o.owner && passive.owner == o.owner)
                return Status::SelfTrade;
            auto qty = std::min(left, passive.quantity);
            fills.push_back({o.order_id, passive.order_id, price, qty});
            left -= qty;
            if (!left)
                break;
        }
        if (!left)
            break;
    }
    if (left && o.tif == TIF::FOK)
        return Status::Unfilled;
    if (events && events->capacity() < fills.size() + 3)
        events->reserve(fills.capacity() + 3);
    bool rests = left && o.type == OrderType::LIMIT && o.tif == TIF::GTC;
    if (rests)
        rest(b, o, left);
    // Commit without allocating. Hash rehash cannot invalidate list/map handles.
    if (replacing) {
        if (!rests || old != o.order_id)
            idx.erase(old);
        unlink(b, previous);
    }
    for (auto &t : fills) {
        auto &q = opposite.begin()->second;
        auto &p = q.front();
        p.quantity -= t.quantity;
        if (!p.quantity) {
            idx.erase(t.passive_id);
            q.pop_front();
            if (q.empty())
                opposite.erase(opposite.begin());
        }
    }
    o.quantity = left;
    return Status::Accepted;
}
} // namespace
void match_into(Order &o, OrderBook &b, std::vector<Trade> &trades) {
    try {
        if (execute(o, b, trades, STP::Allow) != Status::Accepted)
            trades.clear();
    } catch (...) {
        trades.clear();
        throw;
    }
}
std::vector<Trade> match(Order &o, OrderBook &b) {
    std::vector<Trade> trades;
    match_into(o, b, trades);
    return trades;
}
const std::vector<Event> &MatchingEngine::modify(uint64_t id, int64_t price, int64_t qty) {
    auto it = book.order_index.find(id);
    Order o = it == book.order_index.end() ? Order{id, price, qty, Side::BUY, OrderType::LIMIT}
                                           : *it->second.iter;
    o.price = price;
    o.quantity = qty;
    return process(o, true, id, true);
}
const std::vector<Event> &MatchingEngine::process(Order o, bool replacing, uint64_t old,
                                                  bool modifying) {
    if (UINT64_MAX - sequence < book.order_index.size() + 3)
        throw std::overflow_error("sequence exhausted");
    events.clear();
    auto requested = o.quantity;
    Status status;
    try {
        status = execute(o, book, fills, policy, replacing, old, modifying, &events);
    } catch (const std::bad_alloc &) {
        status = Status::Exhausted;
    }
    auto emit = [&](Kind k, uint64_t id, int64_t qty, Trade trade = {}) {
        events.push_back({++sequence, k, status, id, qty, trade});
    };
    if (status != Status::Accepted)
        emit(Kind::Reject, o.order_id, requested);
    else if (o.type == OrderType::CANCEL)
        emit(Kind::Cancel, o.order_id, 0);
    else {
        if (replacing && !modifying)
            emit(Kind::Cancel, old, 0);
        emit(Kind::Ack, o.order_id, requested);
        for (auto t : fills)
            emit(Kind::Trade, o.order_id, t.quantity, t);
        if (o.quantity && (o.type == OrderType::MARKET || o.tif == TIF::IOC))
            emit(Kind::Expire, o.order_id, o.quantity);
    }
    return events;
}
std::vector<std::pair<int64_t, int64_t>> OrderBook::depth(Side side, size_t limit) const {
    std::vector<std::pair<int64_t, int64_t>> result;
    for (auto &[price, q] : side == Side::BUY ? bids : asks) {
        int64_t total = 0;
        for (auto &o : q) {
            if (o.quantity > INT64_MAX - total)
                throw std::overflow_error("depth overflow");
            total += o.quantity;
        }
        result.emplace_back(price, total);
        if (result.size() == limit)
            break;
    }
    return result;
}
