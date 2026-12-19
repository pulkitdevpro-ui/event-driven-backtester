#pragma once

#include "qbt/types.hpp"

#include <cstddef>
#include <deque>
#include <stdexcept>
#include <string>
#include <variant>

namespace qbt {

// New bar arrival injected from the historical feed.
struct MarketEvent {
    Bar bar;
};

// Directional target exposure emitted by a strategy for auditability and decoupling.
struct SignalEvent {
    Timestamp ts = 0;
    std::string symbol;
    double target_weight = 0.0;
};

// Concrete order request dispatched from strategy context to the simulated broker.
struct OrderEvent {
    Order order;
};

// Executed trade emitted by the broker after evaluating eligible orders on a bar.
struct FillEvent {
    Fill fill;
};

// Closed discriminated union of all simulation events processed by the engine.
using Event = std::variant<MarketEvent, SignalEvent, OrderEvent, FillEvent>;

// FIFO event bus decoupling data ingestion, signal generation, order routing, and fills.
class EventQueue {
public:
    void push(Event event) { queue_.push_back(std::move(event)); }

    [[nodiscard]] Event pop() {
        if (queue_.empty()) {
            throw std::out_of_range("EventQueue::pop() called on empty queue");
        }
        Event event = std::move(queue_.front());
        queue_.pop_front();
        return event;
    }

    [[nodiscard]] bool empty() const noexcept { return queue_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return queue_.size(); }
    void clear() noexcept { queue_.clear(); }

private:
    std::deque<Event> queue_;
};

}  // namespace qbt
