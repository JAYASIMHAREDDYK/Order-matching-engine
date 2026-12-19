#include "matching_engine.hpp"
#ifndef BASELINE
#include "writer.hpp"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <random>
#include <thread>
#ifdef __linux__
#include <sched.h>
#endif
using namespace std;
using Timer = chrono::steady_clock;
static thread_local uint64_t allocations;
void *operator new(size_t n) {
    ++allocations;
    if (auto p = malloc(max(n, size_t(1))))
        return p;
    throw bad_alloc();
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
#ifndef _MSC_VER
void *operator new(size_t n, align_val_t alignment) {
    ++allocations;
    void *p = nullptr;
    if (!posix_memalign(&p, max(sizeof(void *), size_t(alignment)), max(size_t(1), n)))
        return p;
    throw bad_alloc();
}
void operator delete(void *p, align_val_t) noexcept { free(p); }
void operator delete(void *p, size_t, align_val_t) noexcept { free(p); }
#endif
void pin(int cpu) {
    if (cpu < 0)
        return;
#ifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    if (cpu >= CPU_SETSIZE)
        throw invalid_argument("cpu");
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set))
        throw runtime_error("affinity");
#else
    throw runtime_error("Linux only");
#endif
}
void report(string name, vector<double> &samples, int batch, uint64_t calls) {
    sort(samples.begin(), samples.end());
    cout << name << ',' << 1e9 * samples.size() / accumulate(samples.begin(), samples.end(), 0.)
         << ',' << batch;
    for (double p : {.5, .9, .99, .999, 1.})
        cout << ',' << samples[size_t(ceil(p * samples.size())) - 1];
    cout << ',' << calls << '\n';
}
int main(int argc, char **argv) {
    auto arg = [&](int i, int d) { return argc > i ? stoi(argv[i]) : d; };
    int depth = arg(1, 1024), batch = arg(2, 32), runs = arg(3, 1000), seed = arg(4, 42),
        mix = arg(5, 50), warm = arg(6, 100), cpu = arg(7, -1), worker = arg(8, -1);
    if (batch < 1 || depth / 4 < batch || depth > 10000000 || runs < 1 || warm < 0 || mix < 0 ||
        mix > 100)
        return 2;
    cerr << "Order bytes " << sizeof(Order) << " location bytes " << sizeof(OrderLocation)
         << " clock ns " << 1e9 * Timer::period::num / Timer::period::den << '\n';
    cout << "scenario,orders_s,batch,p50_ns,p90_ns,p99_ns,p999_ns,max_ns,new_calls\n";
    vector<double> samples(runs);
    vector<Order> input(batch);
    vector<Trade> trades;
    trades.reserve(depth);
    uint64_t checksum = 0;
    {
        OrderBook probe;
        auto before = allocations;
        Order o{1, 100, 1, Side::BUY, OrderType::LIMIT};
        match_into(o, probe, trades);
        cerr << "cold insertion new calls " << allocations - before << "\n";
    }
#ifndef BASELINE
    Writer<1024> w;
    atomic<int> done{0};
    atomic<bool> stop{false};
    uint64_t worker_calls = 0;
    thread consumer([&] {
        pin(worker);
        while (!stop.load()) {
            auto before = allocations;
            if (w.poll()) {
                worker_calls += allocations - before;
                done.fetch_add(1, memory_order_release);
            }
        }
    });
    pin(cpu);
    for (string name : {"direct_events", "queue"}) {
        MatchingEngine direct;
        auto &engine = name == "queue" ? w.engine : direct;
        uint64_t calls = 0;
        for (int r = -warm; r < runs; r++) {
            engine.book.clear();
            for (int i = 0; i < depth; i++)
                engine.submit({uint64_t(i), 100, 1, Side::SELL, OrderType::LIMIT});
            done = 0;
            worker_calls = 0;
            auto before = allocations;
            bool queued = name == "queue";
            auto start = Timer::now();
            for (int i = 0; i < batch; i++) {
                Order o{uint64_t(i + depth), 100, 1, Side::BUY, OrderType::LIMIT};
                if (queued) {
                    while (!w.send(o)) {
                    }
                } else
                    direct.submit(o);
            }
            if (queued)
                while (done.load(memory_order_acquire) != batch) {
                }
            auto end = Timer::now();
            if (r >= 0) {
                samples[r] = chrono::duration<double, nano>(end - start).count() / batch;
                calls += allocations - before + worker_calls;
            }
            if (engine.book.order_index.size() != size_t(depth - batch))
                abort();
        }
        report(name, samples, batch, calls);
    }
    stop = true;
    consumer.join();
#else
    pin(cpu);
#endif
    for (string name : {"insert", "cancel", "modify", "single", "multi", "market", "mixed"}) {
        pmr::unsynchronized_pool_resource pool;
        OrderBook book(&pool);
        book.order_index.reserve(depth + batch);
#ifndef BASELINE
        MatchingEngine modifiers(STP::Allow, &pool);
#else
        if (name == "modify")
            continue;
#endif
        mt19937 rng(seed);
        uint64_t calls = 0;
        for (int r = -warm; r < runs; r++) {
            book.clear();
#ifndef BASELINE
            modifiers.book.clear();
#endif
            for (int i = 0; i < depth; i++) {
                Order o{uint64_t(i), name == "single" ? 100 : 100 + i, 2, Side::SELL,
                        OrderType::LIMIT};
#ifndef BASELINE
                if (name == "modify") {
                    modifiers.submit(o);
                    continue;
                }
#endif
                match_into(o, book, trades);
            }
            for (int i = 0; i < batch; i++) {
                Order o{uint64_t(depth + i), 100 + depth, 2, Side::BUY, OrderType::LIMIT};
                if (name == "insert" || (name == "mixed" && int(rng() % 100) >= mix))
                    o.price = 99 - i % 50;
                if (name == "cancel")
                    o = {uint64_t((int64_t(i) * depth) / batch), 0, 0, Side::SELL,
                         OrderType::CANCEL};
                if (name == "market")
                    o.type = OrderType::MARKET;
                if (name == "multi")
                    o.quantity = 8;
                input[i] = o;
            }
            auto before = allocations;
            auto start = Timer::now();
#ifndef BASELINE
            if (name == "modify") {
                for (int i = 0; i < batch; i++)
                    checksum += modifiers.modify(i, 100 + i, 1).size();
            } else
#endif
                for (auto &o : input) {
                    match_into(o, book, trades);
                    checksum += trades.size();
                }
            auto end = Timer::now();
            if (r >= 0) {
                samples[r] = chrono::duration<double, nano>(end - start).count() / batch;
                calls += allocations - before;
            }
        }
        report(name, samples, batch, calls);
    }
    cerr << "checksum " << checksum << '\n';
}
