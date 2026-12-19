#pragma once

#include "qbt/types.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace qbt {

// Restricted view exposed to strategies so they can read current account state and
// queue orders without mutating broker books, portfolio internals, or future bars.
class Context {
public:
    virtual ~Context() = default;

    // Timestamp of the bar currently being processed.
    [[nodiscard]] virtual Timestamp now() const noexcept = 0;

    // Current signed position quantity for symbol (+long, -short, 0 flat).
    [[nodiscard]] virtual std::int64_t position(const std::string& symbol) const = 0;

    // Current uninvested cash balance.
    [[nodiscard]] virtual double cash() const noexcept = 0;

    // Current marked-to-market total account equity.
    [[nodiscard]] virtual double equity() const noexcept = 0;

    // Latest observed close price for symbol (no future bars are ever visible).
    [[nodiscard]] virtual std::optional<double> last_price(const std::string& symbol) const = 0;

    // Net signed share quantity of working and queued orders for symbol.
    [[nodiscard]] virtual std::int64_t open_order_quantity(const std::string& symbol) const = 0;

    // Queues a market order tagged with now() so it can only fill on a later timestamp.
    virtual OrderId submit_market(const std::string& symbol, Side side, std::int64_t quantity) = 0;

    // Queues a GTC limit order tagged with now() so it can only fill on a later timestamp.
    virtual OrderId submit_limit(const std::string& symbol, Side side, std::int64_t quantity,
                                 double limit_price) = 0;

    // Cancels a working or not-yet-routed order by ID; returns true if removed.
    virtual bool cancel(OrderId order_id) = 0;

    // Records an informational SignalEvent for the current timestamp.
    virtual void emit_signal(const std::string& symbol, double target_weight) = 0;

    // Computes delta shares toward target_percent of current equity (accounting for open orders)
    // and submits a market order if non-zero.
    virtual std::optional<OrderId> order_target_percent(const std::string& symbol,
                                                        double target_percent) = 0;
};

// Base interface implemented by trading strategies driven bar-by-bar by Engine.
class Strategy {
public:
    virtual ~Strategy() = default;

    // Called once before the first bar arrives (if feed is non-empty, or with ts=0 if empty).
    virtual void on_start(Context& /*ctx*/) {}

    // Called once per incoming bar after prior fills have been applied and marked to market.
    virtual void on_bar(const Bar& bar, Context& ctx) = 0;

    // Called whenever an order previously submitted by this strategy executes.
    virtual void on_fill(const Fill& /*fill*/, Context& /*ctx*/) {}

    // Called once after the final bar and final equity snapshot are processed.
    virtual void on_end(Context& /*ctx*/) {}
};

}  // namespace qbt
