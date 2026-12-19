#pragma once
#include <cstdint>
#include <list>
#include <map>
#include <memory_resource>
#include <unordered_map>
#include <vector>
enum class Side : uint8_t { BUY, SELL };
enum class OrderType : uint8_t { LIMIT, MARKET, CANCEL };
enum class TIF : uint8_t { GTC, IOC, FOK };
enum class STP : uint8_t { Allow, RejectIncoming };
struct Order {
    uint64_t order_id;
    int64_t price, quantity;
    Side side;
    OrderType type;
    TIF tif = TIF::GTC;
    bool post_only = false;
    uint64_t owner = 0;
};
struct Trade {
    uint64_t aggressor_id, passive_id;
    int64_t price, quantity;
};
struct PriceCompare {
    bool descending;
    bool operator()(int64_t a, int64_t b) const noexcept { return descending ? a > b : a < b; }
};
using PriceLevels = std::pmr::map<int64_t, std::pmr::list<Order>, PriceCompare>;
struct OrderLocation {
    PriceLevels::iterator level;
    std::pmr::list<Order>::iterator iter;
};
struct OrderBook {
    using Queue = std::pmr::list<Order>;
    PriceLevels bids, asks;
    std::pmr::unordered_map<uint64_t, OrderLocation> order_index;
    OrderBook(std::pmr::memory_resource *mr = std::pmr::new_delete_resource())
        : bids(PriceCompare{true}, mr), asks(PriceCompare{false}, mr), order_index(mr) {}
    OrderBook(const OrderBook &) = delete;
    OrderBook &operator=(const OrderBook &) = delete;
    int64_t best_bid() const { return bids.empty() ? 0 : bids.begin()->first; }
    int64_t best_ask() const { return asks.empty() ? INT64_MAX : asks.begin()->first; }
    int64_t spread() const { return best_ask() - best_bid(); }
    void clear() {
        order_index.clear();
        bids.clear();
        asks.clear();
    }
    std::vector<std::pair<int64_t, int64_t>> depth(Side side, size_t limit = 0) const;
};
// Destroy containers before the resource, then the backing store.
class BookPool {
    std::vector<std::byte> storage;
    std::pmr::monotonic_buffer_resource arena;
  public:
    std::pmr::unsynchronized_pool_resource pool;
    explicit BookPool(size_t bytes)
        : storage(bytes), arena(storage.data(), bytes, std::pmr::null_memory_resource()),
          pool(&arena) {}
};
