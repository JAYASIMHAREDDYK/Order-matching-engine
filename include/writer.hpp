#pragma once
#include "matching_engine.hpp"
#include "ring_buffer.hpp"
// Exactly one producer calls send. Only the consumer touches engine and poll.
template <size_t N> struct Writer {
    RingBuffer<Order, N> input;
    MatchingEngine engine;
    bool send(const Order &o) { return input.push(o); }
    bool poll() { return poll([](const auto &) {}); }
    template <class Sink> bool poll(Sink &&sink) {
        Order o;
        if (!input.pop(o))
            return false;
        sink(engine.submit(o));
        return true;
    }
};
