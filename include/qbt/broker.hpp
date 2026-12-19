#pragma once

#include "qbt/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qbt {

// Transaction cost assumptions applied to every simulated fill so backtests
// never overstate returns with frictionless execution.
struct CostModel {
    double commission_per_share = 0.0;
    double commission_bps = 0.0;
    double min_commission = 0.0;
    double slippage_bps = 0.0;

    // Throws std::invalid_argument if any parameter is negative, non-finite, or >= 100% slippage.
    void validate() const;

    // Computes total commission for a fill of quantity shares at exec_price.
    [[nodiscard]] double compute_commission(std::int64_t quantity, double exec_price) const;

    // Adjusts a reference fill price adversely according to trade side and slippage_bps.
    [[nodiscard]] double apply_slippage(double reference_price, Side side) const;
};

// Simulates order execution strictly on bars after submission to eliminate look-ahead bias.
class SimulatedBroker {
public:
    explicit SimulatedBroker(CostModel cost_model = {});

    // Reserves the next monotonic order ID so queued OrderEvents carry stable IDs for cancel().
    [[nodiscard]] OrderId allocate_order_id() noexcept;

    // Inserts a validated order (with an ID allocated by this broker or non-zero unique ID)
    // into the working book; throws std::invalid_argument on invalid fields or duplicate ID.
    void enqueue_order(Order order);

    // Queues a validated market or GTC limit order tagged with submitted_ts.
    // Throws std::invalid_argument on empty symbol, non-positive quantity, or bad limit price.
    OrderId submit_order(const std::string& symbol, Side side, OrderType type,
                         std::int64_t quantity, Timestamp submitted_ts, double limit_price = 0.0);

    // Cancels a working order by ID; returns true if an open order was removed.
    bool cancel_order(OrderId order_id);

    // Cancels all open orders, or only those matching symbol when non-empty.
    std::size_t cancel_all(const std::string& symbol = "");

    // Evaluates working orders for bar.symbol submitted strictly before bar.ts.
    // Market fills at bar.open +/- slippage; limit buys fill at min(open, limit) when
    // low <= limit; limit sells fill at max(open, limit) when high >= limit.
    [[nodiscard]] std::vector<Fill> process_bar(const Bar& bar);

    // Returns all currently working (unfilled, uncancelled) orders.
    [[nodiscard]] const std::vector<Order>& open_orders() const noexcept;

    // Net signed share quantity of working orders for symbol (+Buy, -Sell).
    [[nodiscard]] std::int64_t open_order_quantity(const std::string& symbol) const;

    [[nodiscard]] const CostModel& cost_model() const noexcept;

    // Clears all working orders and resets order ID assignment for a fresh run.
    void reset() noexcept;

private:
    CostModel cost_model_;
    std::vector<Order> open_orders_;
    OrderId next_order_id_ = 1;
};

}  // namespace qbt
