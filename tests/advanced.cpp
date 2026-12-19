#include "writer.hpp"
#include <gtest/gtest.h>
#include <random>
#include <thread>
static Order buy(uint64_t id, int64_t q = 1) { return {id, 100, q, Side::BUY, OrderType::LIMIT}; }
static Order sell(uint64_t id, int64_t q = 1) { return {id, 100, q, Side::SELL, OrderType::LIMIT}; }
TEST(Exchange, Atomic) {
    MatchingEngine e(STP::RejectIncoming);
    e.submit(sell(0));
    auto a = sell(1);
    a.owner = 4;
    e.submit(a);
    auto b = buy(2, 3);
    b.tif = TIF::FOK;
    EXPECT_EQ(e.submit(b).front().status, Status::Unfilled);
    b.owner = 4;
    EXPECT_EQ(e.submit(b).front().status, Status::SelfTrade);
    b.tif = TIF::GTC;
    b.post_only = true;
    EXPECT_EQ(e.submit(b).front().status, Status::WouldCross);
    EXPECT_EQ(e.book.depth(Side::SELL).at(0).second, 2);
    b.owner = 0;
    b.post_only = false;
    b.tif = TIF::FOK;
    b.quantity = 2;
    auto v = e.submit(b);
    ASSERT_EQ(v.size(), 3u);
    EXPECT_EQ(v[0].sequence, 6u);
    EXPECT_EQ(v[2].trade.passive_id, 1u);
    EXPECT_TRUE(e.book.order_index.empty());
    b.tif = TIF::IOC;
    EXPECT_EQ(e.submit(b).back().kind, Kind::Expire);
    EXPECT_TRUE(e.book.bids.empty());
    e.submit(sell(9));
    EXPECT_EQ(e.submit(b).back().quantity, 1);
    EXPECT_TRUE(e.book.bids.empty());
}
TEST(Exchange, Priority) {
    MatchingEngine e;
    e.submit(buy(1, 3));
    e.submit(buy(2));
    e.modify(1, 100, 2);
    EXPECT_EQ(e.submit(sell(3)).back().trade.passive_id, 1u);
    e.modify(1, 100, 3);
    EXPECT_EQ(e.replace(1, buy(2)).front().status, Status::Duplicate);
    EXPECT_EQ(e.submit(sell(3)).back().trade.passive_id, 2u);
    auto v = e.replace(1, buy(4));
    ASSERT_EQ(v.size(), 2u);
    EXPECT_EQ(v.front().kind, Kind::Cancel);
    EXPECT_EQ(e.cancel(1).front().status, Status::Unknown);
    auto a = sell(5);
    a.price = 101;
    e.submit(a);
    EXPECT_EQ(e.modify(4, 102, 1).back().trade.price, 101);
    EXPECT_TRUE(e.book.order_index.empty());
    EXPECT_EQ(e.modify(4, 100, 1).front().status, Status::Unknown);
}
TEST(Exchange, Bounds) {
    static_assert(!std::is_copy_constructible_v<OrderBook>);
    MatchingEngine e;
    auto o = buy(1);
    o.side = Side(3);
    EXPECT_EQ(e.submit(o).front().status, Status::Invalid);
    o = buy(1);
    o.type = OrderType(4);
    EXPECT_EQ(e.submit(o).front().status, Status::Invalid);
    o = buy(1);
    o.tif = TIF(4);
    EXPECT_EQ(e.submit(o).front().status, Status::Invalid);
    o = buy(1);
    o.price = INT64_MAX;
    EXPECT_EQ(e.submit(o).front().status, Status::Invalid);
    e.submit(buy(1, INT64_MAX));
    e.submit(buy(2));
    EXPECT_THROW(e.book.depth(Side::BUY), std::overflow_error);
    EXPECT_EQ(e.submit(sell(3, INT64_MAX)).back().quantity, INT64_MAX);
    EXPECT_EQ(e.book.depth(Side::BUY, 1).at(0).second, 1);
}
struct Fault : std::pmr::memory_resource {
    int budget = 100;
    void *do_allocate(size_t n, size_t a) override {
        if (!budget--)
            throw std::bad_alloc();
        return std::pmr::new_delete_resource()->allocate(n, a);
    }
    void do_deallocate(void *p, size_t n, size_t a) override {
        std::pmr::new_delete_resource()->deallocate(p, n, a);
    }
    bool do_is_equal(const memory_resource &x) const noexcept override { return this == &x; }
};
TEST(Exchange, Rollback) {
    for (int i = 0; i < 3; i++) {
        Fault f;
        MatchingEngine e(STP::Allow, &f);
        auto b = buy(1);
        b.price = 99;
        e.submit(b);
        e.submit(sell(2));
        f.budget = i;
        EXPECT_EQ(e.replace(1, buy(3, 2)).front().status, Status::Exhausted);
        EXPECT_EQ(e.book.order_index.size(), 2u);
        EXPECT_EQ(e.book.best_bid(), 99);
        EXPECT_EQ(e.book.best_ask(), 100);
    }
    BookPool pool(65536);
    MatchingEngine e(STP::Allow, &pool.pool);
    uint64_t n = 0;
    while (n < 10000 && e.submit(buy(n)).front().status == Status::Accepted)
        ++n;
    ASSERT_GT(n, 0u);
    ASSERT_LT(n, 10000u);
    EXPECT_EQ(e.book.order_index.size(), n);
    e.cancel(0);
    EXPECT_EQ(e.submit(buy(n)).front().status, Status::Accepted);
}
TEST(Exchange, Randomized) {
    MatchingEngine e;
    std::mt19937 rng(319);
    int64_t balance = 0;
    for (uint64_t i = 1; i <= 5000; i++) {
        auto &idx = e.book.order_index;
        if (!idx.empty() && rng() % 4 == 0) {
            auto it = idx.begin();
            std::advance(it, rng() % idx.size());
            balance -= it->second.iter->quantity;
            e.cancel(it->first);
        } else {
            Order o{i,
                    95 + int64_t(rng() % 11),
                    1 + int64_t(rng() % 10),
                    Side(rng() % 2),
                    OrderType::LIMIT,
                    TIF(rng() % 3)};
            auto v = e.submit(o);
            if (v.front().kind == Kind::Ack)
                balance += o.quantity;
            for (auto &ev : v) {
                if (ev.kind == Kind::Trade)
                    balance -= 2 * ev.quantity;
                if (ev.kind == Kind::Expire)
                    balance -= ev.quantity;
            }
        }
        ASSERT_LT(e.book.best_bid(), e.book.best_ask());
        int64_t sum = 0;
        size_t count = 0;
        for (auto levels : {&e.book.bids, &e.book.asks})
            for (auto &[price, q] : *levels) {
                ASSERT_FALSE(q.empty());
                uint64_t prior = 0;
                for (auto &o : q) {
                    ASSERT_GT(o.order_id, prior);
                    prior = o.order_id;
                    auto loc = idx.at(prior);
                    ASSERT_EQ(&*loc.iter, &o);
                    ASSERT_EQ(&loc.level->second, &q);
                    ASSERT_EQ(o.price, price);
                    ASSERT_GT(o.quantity, 0);
                    sum += o.quantity;
                    ++count;
                }
            }
        ASSERT_EQ(count, idx.size());
        ASSERT_EQ(balance, sum);
    }
}
TEST(SPSC, Wrap) {
    Writer<32> w;
    std::thread producer([&] {
        for (unsigned i = 0; i < 50000; i++)
            while (!w.send(i % 2 ? sell(i) : buy(i))) {
            }
    });
    bool good = true;
    for (unsigned i = 0; i < 50000; i++) {
        while (!w.poll()) {
        }
        good &= w.engine.book.order_index.size() == (1 - i % 2) && w.input.size() <= 32;
        if (i % 2 == 0)
            good &= w.engine.book.order_index.count(i) == 1;
    }
    producer.join();
    EXPECT_TRUE(good);
    EXPECT_TRUE(w.input.empty());
}
#include <filesystem>
#include <fstream>
#include <sstream>
TEST(Exchange, SharedFixture) {
    MatchingEngine e;
    for (int i = 0; i < 3; i++) {
        auto o = sell(i, i + 1);
        o.price += i;
        e.submit(o);
    }
    auto b = buy(7, 3);
    b.price = 101;
    b.tif = TIF::FOK;
    std::ostringstream out;
    for (auto x : e.submit(b))
        if (x.kind == Kind::Trade)
            out << x.sequence << ',' << x.trade.passive_id << ',' << x.trade.price << ','
                << x.quantity << '\n';
    std::ifstream file(std::filesystem::path(__FILE__).parent_path() / "fills.csv");
    ASSERT_TRUE(file);
    std::ostringstream expected;
    expected << file.rdbuf();
    EXPECT_EQ(expected.str(), out.str());
}
TEST(Exchange, LargeSweep) {
    MatchingEngine e(STP::Allow, std::pmr::new_delete_resource(), 0);
    for (uint64_t i = 1; i <= 500; i++)
        e.submit(sell(i));
    Order o = buy(0, 501);
    o.type = OrderType::MARKET;
    auto v = e.submit(o);
    ASSERT_EQ(v.size(), 502u);
    for (uint64_t i = 1; i <= 500; i++) {
        EXPECT_EQ(v[i].trade.passive_id, i);
        EXPECT_EQ(v[i].sequence, 501 + i);
    }
    EXPECT_EQ(v.back().kind, Kind::Expire);
    EXPECT_TRUE(e.book.order_index.empty());
}
TEST(Exchange, RepriceAndReplace) {
    MatchingEngine e(STP::RejectIncoming);
    auto o = buy(1);
    o.post_only = true;
    o.owner = 8;
    e.submit(o);
    auto s = sell(9);
    s.price = 102;
    s.owner = 8;
    e.submit(s);
    EXPECT_EQ(e.modify(1, 102, 2).front().status, Status::WouldCross);
    EXPECT_EQ(e.book.best_bid(), 100);
    o.price = 102;
    o.post_only = false;
    EXPECT_EQ(e.replace(1, o).front().status, Status::SelfTrade);
    o.price = 101;
    e.replace(1, o);
    EXPECT_EQ(e.book.best_bid(), 101);
    EXPECT_EQ(e.cancel(1).front().kind, Kind::Cancel);
    EXPECT_TRUE(e.book.bids.empty());
}
TEST(Exchange, RandomFifo) {
    MatchingEngine e;
    std::mt19937 rng(812);
    std::vector<uint64_t> ids;
    for (uint64_t i = 1; i <= 1000; i++) {
        e.submit(buy(i));
        ids.push_back(i);
        if (rng() % 3 == 0) {
            auto j = rng() % ids.size();
            e.cancel(ids[j]);
            ids.erase(ids.begin() + j);
        }
    }
    auto v = e.submit(sell(1001, ids.size()));
    ASSERT_EQ(v.size(), ids.size() + 1);
    for (size_t i = 0; i < ids.size(); i++)
        EXPECT_EQ(v[i + 1].trade.passive_id, ids[i]);
}

TEST(SPSC, FullAndDelivery) {
    Writer<1> w;
    EXPECT_TRUE(w.send(buy(0)));
    EXPECT_FALSE(w.send(sell(1)));
    EXPECT_EQ(w.input.size(), 1u);
    EXPECT_TRUE(w.poll([](const auto &events) { EXPECT_EQ(events.front().kind, Kind::Ack); }));
    EXPECT_FALSE(w.poll());
    EXPECT_TRUE(w.send(sell(1)));
    EXPECT_TRUE(w.poll([](const auto &events) { EXPECT_EQ(events.back().kind, Kind::Trade); }));
}

TEST(Exchange, LegacyExhaustion) {
    Fault f;
    OrderBook b(&f);
    std::vector<Trade> trades;
    Order a = sell(1);
    match_into(a, b, trades);
    Order o = buy(2, 2);
    f.budget = 0;
    EXPECT_THROW(match_into(o, b, trades), std::bad_alloc);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(o.quantity, 2);
    EXPECT_EQ(b.asks.begin()->second.front().quantity, 1);
    EXPECT_TRUE(b.bids.empty());
}

TEST(Exchange, FokReplaceRollback) {
    MatchingEngine e;
    auto o = buy(1);
    o.price = 99;
    e.submit(o);
    e.submit(sell(2));
    o.price = 100;
    o.quantity = 2;
    o.tif = TIF::FOK;
    EXPECT_EQ(e.replace(1, o).front().status, Status::Unfilled);
    EXPECT_EQ(e.book.best_bid(), 99);
    EXPECT_EQ(e.book.best_ask(), 100);
    o.quantity = 1;
    EXPECT_EQ(e.replace(1, o).back().kind, Kind::Trade);
    EXPECT_TRUE(e.book.order_index.empty());
}
